#!/usr/bin/env python3
"""Write tests/data/links.pdf: 6 pages with an outline and links for the M16 tests.

Pages (PDF user space, origin bottom-left; "crop" is absent where equal to the media box):

    index  printed  MediaBox            CropBox            /Rotate  size as displayed
    0      Page 1   [0 0 612 792]       -                  0        612 x 792
    1      Page 2   [0 0 612 792]       [50 100 450 700]   0        400 x 600
    2      Page 3   [0 0 612 792]       [20 30 420 630]    90       600 x 400
    3      Page 4   [0 0 612 792]       [50 100 450 700]   180      400 x 600
    4      Page 5   [0 0 612 792]       [20 30 420 630]    270      600 x 400
    5      Page 6   [-100 -50 500 750]  -                  0        600 x 800, no links

Every page prints "Page N". Headings with the outline titles sit just below the positions
the outline points to. Link rectangles are stroked in blue. On pages 2 to 5 the first link
has the word "linkbox" inside it, so tests can compare link and text coordinates.

Named destinations are in the /Names tree. "missing" is used and not defined. The outline
and link tables below say what each entry is for. Strings and content streams are not
compressed. Output is deterministic.

usage: python3 tests/data/make_links_pdf.py [OUT]   (default: next to this script)
"""

import pathlib
import sys

CROP_A = (50, 100, 450, 700)
CROP_B = (20, 30, 420, 630)
MEDIA = (0, 0, 612, 792)
# (media box, crop box or None, rotation)
PAGES = [
    (MEDIA, None, 0),
    (MEDIA, CROP_A, 0),
    (MEDIA, CROP_B, 90),
    (MEDIA, CROP_A, 180),
    (MEDIA, CROP_B, 270),
    ((-100, -50, 500, 750), None, 0),
]

# Fixed object numbers. Everything else is numbered from FIRST_FREE.
CATALOG, PAGE_TREE, FONT, FIRST_PAGE = 1, 2, 3, 4
FIRST_CONTENT = FIRST_PAGE + len(PAGES)
FIRST_FREE = FIRST_CONTENT + len(PAGES)


def page(index: int) -> str:
    return "%d 0 R" % (FIRST_PAGE + index)


def text(s: str) -> str:
    """A PDF text string: a literal for plain ASCII, else UTF-16BE with a byte order mark."""
    if all(" " <= c <= "~" for c in s):
        return "(" + s.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)") + ")"
    return "<" + (b"\xfe\xff" + s.encode("utf-16-be")).hex() + ">"


def dest(index: int, view: str) -> str:
    """An explicit destination by page reference."""
    return "[%s %s]" % (page(index), view)


def to(d: str) -> str:
    return "/Dest " + d


def goto(d: str) -> str:
    return "/A << /S /GoTo /D %s >>" % d


def uri(u: str) -> str:
    return "/A << /S /URI /URI %s >>" % text(u)


LAUNCH = "/A << /S /Launch /F (calc.exe) >>"
REMOTE = "/A << /S /GoToR /F (other.pdf) /D [0 /Fit] >>"
NAMED = "/A << /S /Named /N /NextPage >>"
SCRIPT = "/A << /S /JavaScript /JS (app.alert\\(1\\)) >>"

# Name tree entries, sorted by name as the format requires.
NAMED_DESTS = [
    ("dict-dest", "<< /D %s >>" % dest(1, "/FitH 400")),
    ("far-page", "[99 /Fit]"),
    ("upside-down", dest(3, "/XYZ 60 250 0")),
]

# (title, open, destination or action, children)
OUTLINE = [
    ("Chapter 1", True, to(dest(0, "/XYZ 72 700 0")), [
        # Page number instead of a page reference.
        ("Section 1.1", False, to("[1 /XYZ 50 650 null]"), []),
        # Named destination through an action. Its value is a dictionary with /D.
        ("Section 1.2", False, goto("(dict-dest)"), [
            ("Section 1.2.1", False, to(dest(3, "/FitR 60 120 200 500")), []),
        ]),
    ]),
    # Closed. Latin, CJK and a character outside the BMP.
    ("R\u00e9sum\u00e9 \u2013 \u65e5\u672c\u8a9e \U0001d6fc", False, to("(upside-down)"), [
        ("Rotated 90", False, to(dest(2, "/XYZ 100 300 0")), []),
        ("Rotated 270", False, goto(dest(4, "/FitH 300")), []),
    ]),
    ("Views", True, "", [
        ("Fit", False, to(dest(1, "/Fit")), []),
        ("FitB", False, to(dest(1, "/FitB")), []),
        ("FitV", False, to(dest(1, "/FitV 60")), []),
        ("FitBV", False, to(dest(1, "/FitBV 60")), []),
        ("FitBH", False, to(dest(1, "/FitBH 450")), []),
        ("FitH null", False, to(dest(1, "/FitH null")), []),
        ("XYZ null", False, to(dest(1, "/XYZ null null null")), []),
        ("XYZ zero", False, to(dest(0, "/XYZ 0 0 0")), []),
        ("Above the crop box", False, to(dest(1, "/XYZ 50 780 0")), []),
        ("Below the crop box", False, to(dest(1, "/XYZ 50 40 0")), []),
        ("Upside down above", False, to(dest(3, "/XYZ 50 40 0")), []),
        ("Upside down below", False, to(dest(3, "/FitH 780")), []),
    ]),
    ("No target", False, "", [
        ("Missing name", False, to("(missing)"), []),
        ("Missing name in action", False, goto("(missing)"), []),
        ("Page number too high", False, to("[6 /Fit]"), []),
        ("Page number negative", False, to("[-1 /Fit]"), []),
        ("Name to a far page", False, to("(far-page)"), []),
        ("Reference to no page", False, to("[%d 0 R /Fit]" % FONT), []),
        ("Launch", False, LAUNCH, []),
        ("Remote", False, REMOTE, []),
        ("Named", False, NAMED, []),
        ("Script", False, SCRIPT, []),
        ("No action", False, "", []),
    ]),
    ("Web site", False, uri("https://example.com/outline"), []),
    ("  Messy\t\r\n title \x01\x02 here \x7f ", False, to(dest(5, "/XYZ 0 700 0")), []),
    # Left out: no title and no children.
    ("", False, to(dest(0, "/Fit")), []),
    ("\t \n", False, to(dest(0, "/Fit")), []),
    # Kept: no title but a child.
    ("", False, "", [
        ("Child of untitled", False, to(dest(5, "/Fit")), []),
    ]),
]

# Per page: (Rect, destination or action). File order is not the order on the page.
LINKS = [
    [
        ((72, 560, 272, 580), to(dest(3, "/XYZ 60 250 0"))),
        ((72, 530, 272, 550), goto("(dict-dest)")),
        ((72, 500, 272, 520), uri("http://example.com/plain")),
        ((72, 470, 272, 490), uri("https://example.com/a?b=1&c=2#d")),
        ((72, 440, 272, 460), uri("mailto:reader@example.com?subject=Hi")),
        ((72, 410, 272, 430), uri("file:///etc/hostname")),
        ((72, 380, 272, 400), uri("javascript:alert(1)")),
        # None of these is a PdfLink.
        ((72, 350, 272, 370), LAUNCH),
        ((72, 320, 272, 340), REMOTE),
        ((72, 290, 272, 310), NAMED),
        ((72, 260, 272, 280), SCRIPT),
        ((72, 230, 272, 250), to("(missing)")),
        ((72, 200, 272, 220), to("[6 /Fit]")),
        ((72, 170, 272, 190), ""),
        ((300, 560, 300, 580), uri("https://example.com/no-width")),
        ((300, 540, 500, 540), uri("https://example.com/no-height")),
        ((700, 560, 800, 580), uri("https://example.com/off-page")),
        # Swapped corners, then a rectangle that sticks out of the top-left corner.
        ((500, 520, 300, 500), uri("https://example.com/swapped")),
        ((-20, 780, 50, 800), uri("https://example.com/corner")),
    ],
    [
        ((100, 600, 180, 630), uri("https://example.com/page2")),
        # Cut by the crop box, then on the media box but outside the crop box.
        ((20, 680, 90, 720), uri("https://example.com/cut")),
        ((460, 300, 560, 320), uri("https://example.com/cropped-away")),
    ],
    [((100, 200, 180, 230), uri("https://example.com/page3"))],
    [((100, 200, 180, 230), uri("https://example.com/page4"))],
    [((100, 200, 180, 230), to(dest(0, "/XYZ 72 700 0")))],
    [],
]

# Per page: (x, baseline y, size, text).
TEXTS = [
    [(72, 740, 24, "Page 1"), (72, 680, 18, "Chapter 1")]
    + [(76, 565 - 30 * i, 12, s) for i, s in enumerate([
        "Internal link to page 4", "Named link to page 2", "http link", "https link",
        "mailto link", "file link", "javascript link", "Launch action", "Remote action",
        "Named action", "JavaScript action", "Missing name", "Page out of range", "No action",
    ])]
    + [(304, 505, 12, "Swapped corners")],
    [(200, 660, 24, "Page 2"), (60, 632, 18, "Section 1.1"), (60, 382, 18, "Section 1.2"),
     (104, 610, 12, "linkbox")],
    [(200, 330, 24, "Page 3"), (104, 210, 12, "linkbox")],
    [(200, 400, 24, "Page 4"), (104, 210, 12, "linkbox")],
    [(200, 330, 24, "Page 5"), (104, 210, 12, "linkbox")],
    [(0, 600, 24, "Page 6")],
]


def content(index: int) -> bytes:
    ops = ["0 0 1 RG 0.5 w"]
    for (x1, y1, x2, y2), _ in LINKS[index]:
        ops.append("%d %d %d %d re S" % (min(x1, x2), min(y1, y2), abs(x2 - x1), abs(y2 - y1)))
    for x, y, size, s in TEXTS[index]:
        ops.append("BT /F1 %d Tf %d %d Td %s Tj ET" % (size, x, y, text(s)))
    data = "\n".join(ops).encode("ascii")
    return b"<< /Length %d >>\nstream\n" % len(data) + data + b"\nendstream"


def shown(entries) -> int:
    """Number of entries visible below a parent when the parent is open."""
    return sum(1 + (shown(kids) if is_open else 0) for _, is_open, _, kids in entries)


class Builder:
    def __init__(self):
        self.objs = {}
        self.next = FIRST_FREE

    def reserve(self, count: int):
        first = self.next
        self.next += count
        return range(first, first + count)

    def outline_level(self, parent: int, entries):
        """Writes the entries and returns the numbers of the first and the last one."""
        ids = self.reserve(len(entries))
        for i, (title, is_open, action, kids) in enumerate(entries):
            parts = ["/Title " + text(title), "/Parent %d 0 R" % parent, action]
            if i > 0:
                parts.append("/Prev %d 0 R" % ids[i - 1])
            if i + 1 < len(entries):
                parts.append("/Next %d 0 R" % ids[i + 1])
            if kids:
                first, last = self.outline_level(ids[i], kids)
                count = shown(kids) if is_open else -shown(kids)
                parts.append("/First %d 0 R /Last %d 0 R /Count %d" % (first, last, count))
            self.objs[ids[i]] = "<< %s >>" % " ".join(p for p in parts if p)
        return ids[0], ids[-1]


def build() -> bytes:
    b = Builder()
    objs = b.objs
    objs[FONT] = "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
    objs[PAGE_TREE] = "<< /Type /Pages /Kids [%s] /Count %d >>" % (
        " ".join(page(i) for i in range(len(PAGES))), len(PAGES))

    for i, (media, crop, rotate) in enumerate(PAGES):
        parts = ["/Type /Page /Parent %d 0 R" % PAGE_TREE, "/MediaBox [%d %d %d %d]" % media]
        if crop:
            parts.append("/CropBox [%d %d %d %d]" % crop)
        if rotate:
            parts.append("/Rotate %d" % rotate)
        parts.append("/Resources << /Font << /F1 %d 0 R >> >>" % FONT)
        parts.append("/Contents %d 0 R" % (FIRST_CONTENT + i))
        if LINKS[i]:
            ids = b.reserve(len(LINKS[i]))
            for annot, (rect, action) in zip(ids, LINKS[i]):
                objs[annot] = "<< /Type /Annot /Subtype /Link /Border [0 0 0] /Rect [%d %d %d %d] %s >>" % (
                    rect + (action,))
            parts.append("/Annots [%s]" % " ".join("%d 0 R" % a for a in ids))
        objs[FIRST_PAGE + i] = "<< %s >>" % " ".join(parts)
        objs[FIRST_CONTENT + i] = content(i)

    (outlines,) = b.reserve(1)
    first, last = b.outline_level(outlines, OUTLINE)
    objs[outlines] = "<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count %d >>" % (
        first, last, shown(OUTLINE))
    names = " ".join("%s %s" % (text(n), d) for n, d in NAMED_DESTS)
    objs[CATALOG] = (
        "<< /Type /Catalog /Pages %d 0 R /Outlines %d 0 R /Names << /Dests << /Names [%s] >> >> >>"
        % (PAGE_TREE, outlines, names))

    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = {}
    for i in sorted(objs):
        body = objs[i] if isinstance(objs[i], bytes) else objs[i].encode("ascii")
        offsets[i] = len(out)
        out += b"%d 0 obj\n" % i + body + b"\nendobj\n"
    xref = len(out)
    count = max(objs) + 1
    out += b"xref\n0 %d\n0000000000 65535 f \n" % count
    for i in range(1, count):
        out += b"%010d 00000 n \n" % offsets[i]
    out += b"trailer\n<< /Size %d /Root %d 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (count, CATALOG, xref)
    return bytes(out)


if __name__ == "__main__":
    target = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).with_name("links.pdf")
    target.write_bytes(build())
