#include "pdf/HighlightShape.h"

#include "pdf/Selection.h"
#include "pdf/TextLayer.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace
{

RectPts unite(const RectPts& a, const RectPts& b)
{
    const double left = std::min(a.x, b.x);
    const double top = std::min(a.y, b.y);
    const double right = std::max(a.x + a.w, b.x + b.w);
    const double bottom = std::max(a.y + a.h, b.y + b.h);
    return {left, top, right - left, bottom - top};
}

bool holds(const RectPts& r, PointPts p)
{
    return p.x >= r.x && p.x < r.x + r.w && p.y >= r.y && p.y < r.y + r.h;
}

} // namespace

namespace highlightshape
{

std::vector<HighlightPart> parts(const Selection& selection, const TextLayer& layer)
{
    std::vector<HighlightPart> out;
    const TextPos start = selection.start();
    const TextPos end = selection.end();
    for (int page = start.page; page <= end.page; ++page) {
        const std::vector<TextBox>* boxes = layer.boxes(page);
        if (!boxes || boxes->empty())
            continue;
        const int last = static_cast<int>(boxes->size()) - 1;
        const int from = page == start.page ? std::max(start.boxIndex, 0) : 0;
        const int to = page == end.page ? std::min(end.boxIndex, last) : last;
        if (from > to)
            continue;

        HighlightPart part{page, {}};
        const auto addLine = [&](const RectPts& line) {
            if (line.w > 0 && line.h > 0)
                part.rects.push_back(line);
        };
        RectPts line = (*boxes)[static_cast<std::size_t>(from)].bbox;
        for (int i = from + 1; i <= to; ++i) {
            const TextBox& previous = (*boxes)[static_cast<std::size_t>(i) - 1];
            const TextBox& box = (*boxes)[static_cast<std::size_t>(i)];
            if (TextLayer::separator(previous, box) == "\n") {
                addLine(line);
                line = box.bbox;
            } else {
                line = unite(line, box.bbox);
            }
        }
        addLine(line);
        if (!part.rects.empty())
            out.push_back(std::move(part));
    }
    return out;
}

int hit(const std::vector<Highlight>& highlights, int page, PointPts point)
{
    for (std::size_t i = highlights.size(); i-- > 0;) {
        for (const HighlightPart& part : highlights[i].parts) {
            if (part.page != page)
                continue;
            for (const RectPts& rect : part.rects) {
                if (holds(rect, point))
                    return static_cast<int>(i);
            }
        }
    }
    return -1;
}

} // namespace highlightshape
