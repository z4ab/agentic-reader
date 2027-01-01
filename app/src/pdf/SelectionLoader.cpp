#include "pdf/SelectionLoader.h"

#include "pdf/TextLayer.h"

#include <utility>

namespace {

bool isComplete(const Selection& selection, const TextLayer& layer)
{
    // Pages arrive in order, so the last one is usually the one still missing.
    for (int page = selection.end().page; page >= selection.start().page; --page) {
        if (!layer.hasPage(page))
            return false;
    }
    return true;
}

} // namespace

void SelectionLoader::reset(unsigned generation)
{
    m_generation = generation;
    m_requested.clear();
    m_loading.reset();
    m_waitingCopy.reset();
}

std::vector<int> SelectionLoader::select(const std::optional<Selection>& selection,
                                         const TextLayer& layer)
{
    std::vector<int> pages;
    m_loading.reset();
    if (!selection)
        return pages;
    for (int page = selection->start().page; page <= selection->end().page; ++page) {
        if (layer.hasPage(page))
            continue;
        m_loading = selection;
        if (m_requested.insert(page).second)
            pages.push_back(page);
    }
    return pages;
}

bool SelectionLoader::copy(const Selection& selection, const TextLayer& layer)
{
    m_waitingCopy.reset();
    if (isComplete(selection, layer))
        return true;
    m_waitingCopy = selection;
    return false;
}

bool SelectionLoader::store(TextLayer& layer, int page, std::vector<TextBox> boxes)
{
    if (layer.hasPage(page))
        return false;
    layer.setBoxes(page, std::move(boxes));
    return true;
}

bool SelectionLoader::finishedSelection(const TextLayer& layer)
{
    if (!m_loading || !isComplete(*m_loading, layer))
        return false;
    m_loading.reset();
    return true;
}

std::optional<Selection> SelectionLoader::finishedCopy(const TextLayer& layer)
{
    if (!m_waitingCopy || !isComplete(*m_waitingCopy, layer))
        return std::nullopt;
    return std::exchange(m_waitingCopy, std::nullopt);
}
