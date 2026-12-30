#pragma once

#include "pdf/PdfDocument.h"
#include "pdf/Selection.h"

#include <optional>
#include <unordered_set>
#include <vector>

class TextLayer;

// What PdfView keeps track of while a RenderWorker loads the text of the
// selected pages: which pages were requested, whether the current selection is
// still incomplete, and a copy that waits for its pages. It holds no text and
// never loads any. UI thread only.
class SelectionLoader
{
public:
    // Another document was opened, or the open one closed: forgets everything,
    // the waiting copy too. Results before `generation` are refused from now on.
    void reset(unsigned generation);
    // The generation for text requests of this document.
    unsigned generation() const { return m_generation; }
    // False for a result of a document shown before this one.
    bool accepts(unsigned generation) const { return generation >= m_generation; }

    // The selection changed. Returns its pages, in order, that `layer` lacks and
    // that were not returned before for this document. The caller requests them.
    std::vector<int> select(const std::optional<Selection>& selection, const TextLayer& layer);

    // The user copies `selection`, which replaces a waiting copy. True when all
    // of its pages are loaded, so the caller copies it now. Otherwise the copy
    // waits for finishedCopy().
    bool copy(const Selection& selection, const TextLayer& layer);

    // Stores the text of `page` unless the layer has it: a loaded page keeps its
    // boxes, because selections refer to them by index. Returns whether it did.
    static bool store(TextLayer& layer, int page, std::vector<TextBox> boxes);

    // Ask both after pages were added to `layer`. Each answers once.
    // True when the last missing page of the current selection has arrived.
    bool finishedSelection(const TextLayer& layer);
    // The waiting copy when its last missing page has arrived.
    std::optional<Selection> finishedCopy(const TextLayer& layer);

private:
    unsigned m_generation = 0;
    std::unordered_set<int> m_requested;
    // The current selection while it lacks pages.
    std::optional<Selection> m_loading;
    std::optional<Selection> m_waitingCopy;
};
