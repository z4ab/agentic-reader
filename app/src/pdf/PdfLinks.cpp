#include "pdf/PdfLinks.h"

#include "PathText.h"
#include "pdf/PdfBytes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <new>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// poppler's core API, which is not stable. Keep every use of it in this file. The headers
// have common names (Error.h, Object.h), so they come after all others.
#include <Annot.h>
#include <Catalog.h>
#include <GlobalParams.h>
#include <Link.h>
#include <PDFDoc.h>
#include <Page.h>
#include <Stream.h>
#include <UTF.h>
#include <UnicodeMapFuncs.h>
#include <goo/GooString.h>

namespace {

constexpr int kMaxDepth = 32;
constexpr int kMaxEntries = 10000;
// UTF-8 bytes. A title is one line in a narrow pane.
constexpr std::size_t kMaxTitleBytes = 4096;
// Bytes of a title in the file that are looked at. UTF-16 needs at most 2 per byte of UTF-8,
// so this leaves as much again for whitespace that is collapsed. Even, to keep UTF-16 whole.
constexpr std::size_t kMaxRawTitleBytes = 16384;
// Bytes. A longer address is dropped, never cut: a cut one points somewhere else.
constexpr std::size_t kMaxUriBytes = 8192;
constexpr int kMaxNameTreeDepth = 64;
constexpr std::size_t kMaxNameTreeNodes = 100000;

// Turns PDF user space into page points as displayed.
class PageTransform
{
public:
    explicit PageTransform(const Page& page)
        : m_crop(*page.getCropBox())
        , m_sideways(page.getRotate() == 90 || page.getRotate() == 270)
    {
        page.getDefaultCTM(m_ctm, 72, 72, 0, false, true);
    }

    bool sideways() const { return m_sideways; }

    // The nearest point on the page. Clamping first also keeps the result finite.
    PointPts toPage(double x, double y) const
    {
        x = std::clamp(x, m_crop.x1, m_crop.x2);
        y = std::clamp(y, m_crop.y1, m_crop.y2);
        return {m_ctm[0] * x + m_ctm[2] * y + m_ctm[4], m_ctm[1] * x + m_ctm[3] * y + m_ctm[5]};
    }

private:
    PDFRectangle m_crop;
    bool m_sideways;
    double m_ctm[6];
};

std::optional<double> topOf(const LinkDest& dest)
{
    switch (dest.getKind()) {
    case destXYZ:
    case destFitH:
    case destFitBH:
        return dest.getChangeTop() ? std::optional(dest.getTop()) : std::nullopt;
    case destFitR:
        // Always has a top. poppler does not set getChangeTop() for this kind.
        return dest.getTop();
    default:
        return std::nullopt;
    }
}

// Whether poppler can read the name tree of destinations safely. It does so recursively, so
// a deep tree would overflow the stack. A node used twice is refused too: it is no tree, and
// poppler would read the shared part again each time.
bool isNameTreeSafe(XRef& xref)
{
    const Object catalog = xref.getCatalog();
    if (!catalog.isDict()) {
        return true;
    }
    const Object names = catalog.dictLookup("Names");
    if (!names.isDict()) {
        return true;
    }

    std::unordered_set<int> seen;
    const auto isRepeated = [&seen](const Object& value) {
        return value.isRef() && !seen.insert(value.getRefNum()).second;
    };
    struct Node
    {
        Object dict;
        int depth;
    };
    std::vector<Node> pending;
    pending.push_back({names.dictLookup("Dests"), 1});
    std::size_t nodes = 1;
    while (!pending.empty()) {
        const Node node = std::move(pending.back());
        pending.pop_back();
        if (!node.dict.isDict()) {
            continue;
        }
        if (node.depth > kMaxNameTreeDepth || isRepeated(node.dict.dictLookupNF("Names"))
            || isRepeated(node.dict.dictLookupNF("Kids"))) {
            return false;
        }
        const Object kids = node.dict.dictLookup("Kids");
        if (!kids.isArray()) {
            continue;
        }
        nodes += static_cast<std::size_t>(kids.arrayGetLength());
        if (nodes > kMaxNameTreeNodes) {
            return false;
        }
        for (int i = 0; i < kids.arrayGetLength(); ++i) {
            if (isRepeated(kids.arrayGetNF(i))) {
                return false;
            }
            pending.push_back({kids.arrayGet(i), node.depth + 1});
        }
    }
    return true;
}

// Turns poppler's actions into targets and URIs.
class ActionReader
{
public:
    explicit ActionReader(PDFDoc& doc)
        : m_doc(doc)
    {
    }

    // Sets `target` or `uri`, or neither for an action the reader does not follow.
    void read(const LinkAction& action, std::optional<PdfTarget>& target, std::string& uri)
    {
        if (action.getKind() == actionGoTo) {
            target = resolve(static_cast<const LinkGoTo&>(action));
        } else if (action.getKind() == actionURI) {
            const std::string& text = static_cast<const LinkURI&>(action).getURI();
            if (text.size() <= kMaxUriBytes) {
                uri = text;
            }
        }
    }

private:
    std::unique_ptr<LinkDest> findNamed(const GooString& name)
    {
        // poppler looks in the old /Dests dictionary and reads the tree only without one.
        if (!m_doc.getCatalog()->getDests()->isDict()) {
            if (!m_nameTreeSafe) {
                m_nameTreeSafe = isNameTreeSafe(*m_doc.getXRef());
            }
            if (!*m_nameTreeSafe) {
                return nullptr;
            }
        }
        return m_doc.findDest(&name);
    }

    std::optional<PdfTarget> resolve(const LinkGoTo& action)
    {
        std::unique_ptr<LinkDest> named;
        const LinkDest* dest = action.getDest();
        if (!dest && action.getNamedDest()) {
            named = findNamed(*action.getNamedDest());
            dest = named.get();
        }
        if (!dest) {
            return std::nullopt;
        }

        // 1-based. findPage() gives 0 for a reference to something else.
        const int number =
            dest->isPageRef() ? m_doc.findPage(dest->getPageRef()) : dest->getPageNum();
        const Page* page = m_doc.getPage(number);
        if (!page) {
            return std::nullopt;
        }

        PdfTarget target{number - 1, std::nullopt};
        if (const auto top = topOf(*dest)) {
            const PageTransform transform(*page);
            if (!transform.sideways()) {
                target.y = transform.toPage(0, *top).y;
            }
        }
        return target;
    }

    PDFDoc& m_doc;
    // Unset until the first name is looked up.
    std::optional<bool> m_nameTreeSafe;
};

bool isSpaceOrControl(Unicode c)
{
    return c <= 0x20 || (c >= 0x7F && c <= 0xA0) || c == 0x1680 || (c >= 0x2000 && c <= 0x200A)
        || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// `raw` is a PDF text string.
std::string cleanTitle(std::string_view raw)
{
    std::vector<Unicode> title = TextStringToUCS4(raw.substr(0, kMaxRawTitleBytes));
    if (raw.size() > kMaxRawTitleBytes && !title.empty()) {
        // May be the first half of a surrogate pair.
        title.pop_back();
    }
    std::string out;
    bool space = false;
    for (const Unicode c : title) {
        if (isSpaceOrControl(c)) {
            space = true;
            continue;
        }
        char utf8[8];
        const auto length = static_cast<std::size_t>(mapUTF8(c, utf8, sizeof utf8));
        const bool addSpace = space && !out.empty();
        if (out.size() + (addSpace ? 1 : 0) + length > kMaxTitleBytes) {
            break;
        }
        if (addSpace) {
            out += ' ';
        }
        space = false;
        out.append(utf8, length);
    }
    return out;
}

// Reads the outline dictionaries itself instead of through poppler's OutlineItem. That class
// reads a whole list before a limit can apply, converts titles of any length, and follows an
// action's /Next chain recursively, which overflows the stack on a long one.
class OutlineReader
{
public:
    OutlineReader(XRef& xref, ActionReader& actions)
        : m_xref(xref)
        , m_actions(actions)
    {
    }

    // `parent` holds the /First reference of the list.
    std::vector<OutlineEntry> readChildren(const Object& parent, int depth)
    {
        std::vector<OutlineEntry> entries;
        if (depth > kMaxDepth) {
            return entries;
        }
        Object ref = parent.dictLookupNF("First").copy();
        // Each object is read once: an outline is a tree, so a second visit means a cycle
        // or a shared branch. The set therefore also counts the entries read.
        while (ref.isRef() && m_seen.size() < kMaxEntries
               && m_seen.insert(ref.getRefNum()).second) {
            const Object dict = ref.fetch(&m_xref);
            if (!dict.isDict()) {
                break;
            }
            const Object count = dict.dictLookup("Count");
            OutlineEntry entry{readTitle(dict), std::nullopt, {}, count.isInt() && count.getInt() > 0,
                               readChildren(dict, depth + 1)};
            if (!entry.title.empty() || !entry.children.empty()) {
                readAction(dict, entry);
                entries.push_back(std::move(entry));
            }
            ref = dict.dictLookupNF("Next").copy();
        }
        return entries;
    }

private:
    std::string readTitle(const Object& dict)
    {
        const Object& value = dict.dictLookupNF("Title");
        if (!value.isRef()) {
            return value.isString() ? cleanTitle(value.getString()) : std::string();
        }
        // Many entries can share one huge string, which poppler would parse each time.
        const auto [it, isNew] = m_titles.try_emplace(value.getRefNum());
        if (isNew) {
            const Object title = value.fetch(&m_xref);
            if (title.isString()) {
                it->second = cleanTitle(title.getString());
            }
        }
        return it->second;
    }

    // Like poppler, /Dest wins over /A, also when it is broken.
    void readAction(const Object& dict, OutlineEntry& entry)
    {
        const Object dest = dict.dictLookup("Dest");
        if (!dest.isNull()) {
            m_actions.read(LinkGoTo(&dest), entry.target, entry.uri);
            return;
        }
        const Object& actionValue = dict.dictLookupNF("A");
        if (isOversized(actionValue)) {
            return;
        }
        const Object action = actionValue.fetch(&m_xref);
        if (!action.isDict()) {
            return;
        }
        const Object kind = action.dictLookup("S");
        if (kind.isName("GoTo")) {
            const Object to = action.dictLookup("D");
            m_actions.read(LinkGoTo(&to), entry.target, entry.uri);
        } else if (kind.isName("URI")) {
            const Object& uriValue = action.dictLookupNF("URI");
            if (isOversized(uriValue)) {
                return;
            }
            const Object uri = uriValue.fetch(&m_xref);
            if (uri.isString() && uri.getString().size() > kMaxUriBytes) {
                rememberOversized(actionValue);
                rememberOversized(uriValue);
                return;
            }
            m_actions.read(LinkURI(&uri, std::nullopt), entry.target, entry.uri);
        }
    }

    bool isOversized(const Object& value) const
    {
        return value.isRef() && m_oversized.contains(value.getRefNum());
    }

    void rememberOversized(const Object& value)
    {
        if (value.isRef()) {
            m_oversized.insert(value.getRefNum());
        }
    }

    XRef& m_xref;
    ActionReader& m_actions;
    std::unordered_set<int> m_seen;
    // By object number.
    std::unordered_map<int, std::string> m_titles;
    // Objects with an address that is too long. Many entries can share one, which poppler
    // would parse each time.
    std::unordered_set<int> m_oversized;
};

// poppler fills in 0 or 1 for a coordinate that is not a number.
bool hasNumericRect(const AnnotLink& link)
{
    const Object rect = link.getAnnotObj().dictLookup("Rect");
    if (!rect.isArrayOfLength(4)) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (!rect.arrayGet(i).isNum()) {
            return false;
        }
    }
    return true;
}

} // namespace

struct PdfLinks::Impl
{
    Impl(const std::string& path, const std::string& password)
        : doc(std::make_unique<GooString>(path), GooString(password), GooString(password))
    {
    }

    Impl(std::vector<char> data, const std::string& password)
        : bytes(std::move(data)),
          doc(std::make_unique<MemStream>(bytes.data(), 0, bytes.size(), Object::null()),
              GooString(password), GooString(password))
    {
    }

    // Keeps poppler's globalParams alive, so it must outlive `doc`. Without a callback
    // poppler writes its errors to stderr, as it does for PdfDocument.
    GlobalParamsIniter globals{nullptr};
    // The file, when `doc` was opened from its bytes.
    std::vector<char> bytes;
    PDFDoc doc;
    ActionReader actions{doc};
};

std::unique_ptr<PdfLinks> PdfLinks::open(const std::filesystem::path& path,
                                         const std::string& password)
try {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return nullptr;
    }
    std::unique_ptr<Impl> impl;
    if (pathtext::isText(path)) {
        impl = std::make_unique<Impl>(pathtext::toUtf8(path), password);
    } else {
        std::optional<std::vector<char>> bytes = readPdfBytes(path);
        if (!bytes)
            return nullptr;
        impl = std::make_unique<Impl>(std::move(*bytes), password);
    }
    if (!impl->doc.isOk()) {
        return nullptr;
    }
    return std::unique_ptr<PdfLinks>(new PdfLinks(std::move(impl)));
} catch (const std::bad_alloc&) {
    return nullptr;
}

PdfLinks::PdfLinks(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

PdfLinks::~PdfLinks() = default;

std::vector<OutlineEntry> PdfLinks::outline() const
{
    const Object* root = m_impl->doc.getCatalog()->getOutline();
    if (!root->isDict()) {
        return {};
    }
    return OutlineReader(*m_impl->doc.getXRef(), m_impl->actions).readChildren(*root, 1);
}

std::vector<PdfLink> PdfLinks::links(int page) const
{
    std::vector<PdfLink> out;
    PDFDoc& doc = m_impl->doc;
    // Checked before the + 1, which would overflow for INT_MAX.
    if (page < 0 || page >= doc.getNumPages()) {
        return out;
    }
    Page* p = doc.getPage(page + 1);
    if (!p) {
        return out;
    }

    const PageTransform transform(*p);
    const std::unique_ptr<Links> annots = p->getLinks();
    for (const std::shared_ptr<AnnotLink>& annot : annots->getLinks()) {
        if (!hasNumericRect(*annot)) {
            continue;
        }
        const PDFRectangle& box = annot->getRect();
        const PointPts a = transform.toPage(box.x1, box.y1);
        const PointPts b = transform.toPage(box.x2, box.y2);
        PdfLink link{{std::min(a.x, b.x), std::min(a.y, b.y), std::abs(a.x - b.x),
                      std::abs(a.y - b.y)},
                     std::nullopt,
                     {}};
        if (link.rect.w <= 0 || link.rect.h <= 0) {
            continue;
        }
        if (const LinkAction* action = annot->getAction()) {
            m_impl->actions.read(*action, link.target, link.uri);
        }
        if (link.target || !link.uri.empty()) {
            out.push_back(std::move(link));
        }
    }
    return out;
}
