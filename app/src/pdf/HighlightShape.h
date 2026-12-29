#pragma once

#include "pdf/PageLayout.h"
#include "project/Highlights.h"

#include <vector>

class Selection;
class TextLayer;

namespace highlightshape
{

// The selection as one rectangle per text line, in reading order, with one part
// per page. A rectangle is the smallest one around the line's selected boxes.
// Rectangles without a size are dropped. Pages the layer has not loaded, or
// with nothing to draw, give no part.
std::vector<HighlightPart> parts(const Selection& selection, const TextLayer& layer);

// Index of the last (topmost) highlight with a rectangle holding the point, or
// -1. The right and bottom edges are outside, as in TextLayer::boxAt().
int hit(const std::vector<Highlight>& highlights, int page, PointPts point);

} // namespace highlightshape
