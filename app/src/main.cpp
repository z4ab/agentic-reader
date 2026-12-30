#include <wx/app.h>
#include <wx/cmdline.h>

#include <filesystem>

#include "MainFrame.h"
#include "PathText.h"

#ifdef __WINDOWS__
#include <wx/msw/wrapwin.h>
#endif

class ReaderApp : public wxApp
{
public:
    bool OnInit() override
    {
        if (!wxApp::OnInit())
            return false;

#ifdef __WINDOWS__
        // Tells the installer that the app runs (AppMutex in agentic-reader.iss). Windows closes it
        // when the process ends. A second window of the app opens the same mutex and runs too.
        ::CreateMutexW(nullptr, FALSE, L"AgenticReaderRunning");
#endif

        auto* frame = new MainFrame();
        frame->Show();
        // Opened once the window is on screen, so an error box has a visible parent.
        // The project panel's file watcher needs the running event loop.
        if (!m_pdfPath.empty())
            frame->CallAfter([frame, path = m_pdfPath] { frame->openFile(path); });
        else
            frame->CallAfter([frame] { frame->restoreSession(); });
        return true;
    }

    // One optional PDF path to open at startup.
    void OnInitCmdLine(wxCmdLineParser& parser) override
    {
        wxApp::OnInitCmdLine(parser);
        parser.AddParam("pdf", wxCMD_LINE_VAL_STRING, wxCMD_LINE_PARAM_OPTIONAL);
    }

    bool OnCmdLineParsed(wxCmdLineParser& parser) override
    {
        if (parser.GetParamCount() > 0)
            m_pdfPath = parser.GetParam(0);
        if (!s_badName.empty())
            m_pdfPath = pathtext::toWx(s_badName);
        return wxApp::OnCmdLineParsed(parser);
    }

    // An argument that is not valid text, which wx reads as another name.
    static inline std::filesystem::path s_badName;

private:
    wxString m_pdfPath;
};

#ifdef __WINDOWS__
wxIMPLEMENT_APP(ReaderApp);
#else
wxIMPLEMENT_APP_NO_MAIN(ReaderApp);

int main(int argc, char** argv)
{
    wxDISABLE_DEBUG_SUPPORT(); // as in wxIMPLEMENT_APP

    // The only argument that is not an option is the PDF.
    for (int i = 1; i < argc; ++i)
        if (!pathtext::isUtf8(argv[i]))
            ReaderApp::s_badName = argv[i];
    return wxEntry(argc, argv);
}
#endif
