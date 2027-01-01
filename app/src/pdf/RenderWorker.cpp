#include "pdf/RenderWorker.h"

#include "pdf/PdfDocument.h"

#include <algorithm>
#include <string>
#include <utility>

wxDEFINE_EVENT(EVT_PAGE_RENDERED, wxThreadEvent);

namespace {

bool sameRequest(const RenderRequest& a, const RenderRequest& b)
{
    return a.page == b.page && a.scale == b.scale && a.generation == b.generation &&
           a.withText == b.withText;
}

} // namespace

RenderWorker::RenderWorker(wxEvtHandler* sink, std::filesystem::path path, std::string password)
    : m_sink(sink)
    , m_path(std::move(path))
    , m_password(std::move(password))
    , m_thread(&RenderWorker::run, this)
{
}

RenderWorker::~RenderWorker()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        m_queue.clear();
        m_textQueue.clear();
    }
    m_wake.notify_one();
    m_thread.join();
}

void RenderWorker::setRequests(std::vector<RenderRequest> requests)
{
    {
        std::lock_guard lock(m_mutex);
        m_queue.clear();
        for (const RenderRequest& r : requests) {
            if (!m_current || !sameRequest(*m_current, r))
                m_queue.push_back(r);
        }
    }
    m_wake.notify_one();
}

void RenderWorker::clear()
{
    std::lock_guard lock(m_mutex);
    m_queue.clear();
}

void RenderWorker::requestText(std::vector<int> pages, unsigned generation)
{
    {
        std::lock_guard lock(m_mutex);
        for (const int page : pages) {
            if (m_currentText && m_currentText->page == page
                && generation <= m_currentText->generation)
                continue; // its result is on the way
            const auto [it, added] = m_textGenerations.try_emplace(page, generation);
            if (added)
                m_textQueue.push_back(page);
            else
                it->second = std::max(it->second, generation);
        }
    }
    m_wake.notify_one();
}

void RenderWorker::run()
{
    // Opened here so a large file does not stall the UI thread.
    std::string error;
    const std::unique_ptr<PdfDocument> doc = PdfDocument::open(m_path, m_password, error);

    std::unique_lock lock(m_mutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_stop || !m_queue.empty() || !m_textQueue.empty(); });
        if (m_stop)
            return;

        if (m_queue.empty()) {
            const int page = m_textQueue.front();
            m_textQueue.pop_front();
            const auto it = m_textGenerations.find(page);
            const TextRequest req{page, it->second};
            m_textGenerations.erase(it);
            m_currentText = req;
            lock.unlock();

            auto* event = new wxThreadEvent(EVT_PAGE_RENDERED);
            event->SetPayload(RenderResult{req.page, 0, req.generation, wxImage(),
                                           doc ? doc->textBoxes(req.page) : std::vector<TextBox>()});
            wxQueueEvent(m_sink, event);

            lock.lock();
            m_currentText.reset();
            continue;
        }

        const RenderRequest req = m_queue.front();
        m_queue.pop_front();
        m_current = req;
        lock.unlock();

        auto* event = new wxThreadEvent(EVT_PAGE_RENDERED);
        {
            RenderResult result{req.page, req.scale, req.generation,
                                doc ? doc->renderPage(req.page, req.scale) : wxImage(),
                                std::nullopt};
            // text_list() is slow on dense pages, so it runs here with the render.
            if (req.withText && doc)
                result.textBoxes = doc->textBoxes(req.page);
            event->SetPayload(std::move(result));
        }
        // `result` died with its scope above, so the event holds the only
        // reference to the image before it crosses threads.
        wxQueueEvent(m_sink, event);

        lock.lock();
        m_current.reset();
    }
}
