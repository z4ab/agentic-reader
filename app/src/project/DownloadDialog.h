#pragma once

#include <wx/dialog.h>
#include <wx/timer.h>
#include <wx/webrequest.h>

#include <filesystem>
#include <string>

class wxButton;
class wxCommandEvent;
class wxGauge;
class wxStaticText;
class wxTextCtrl;
class wxTimerEvent;

// File > Open Link: downloads a PDF from a link into the open folder. Ends with
// wxID_OK once the file is in place. A failed or cancelled download shows why,
// leaves nothing in the folder and keeps the dialog open, so the user can
// retry. Cancel with no download running ends the dialog with wxID_CANCEL.
//
// The download's temp file is in `folder`, so the final rename is atomic and a
// full disk shows up during the download. Its name has no .pdf extension, so
// the project panel does not list it.
class DownloadDialog : public wxDialog
{
public:
    DownloadDialog(wxWindow* parent, const std::filesystem::path& folder);

    // The downloaded file. Valid after ShowModal() returns wxID_OK.
    const std::filesystem::path& savedPath() const { return m_savedPath; }

private:
    bool downloading() const;
    void updateControls();
    void showError(const wxString& message);
    // Moves the finished temp file into the folder. Returns the error, or an
    // empty string after success.
    wxString finish(const wxString& tempFile);

    void onLinkChanged(wxCommandEvent& event);
    void onNameChanged(wxCommandEvent& event);
    void onDownload(wxCommandEvent& event);
    void onCancel(wxCommandEvent& event);
    void onRequestState(wxWebRequestEvent& event);
    void onProgressTimer(wxTimerEvent& event);

    std::filesystem::path m_folder;
    std::filesystem::path m_savedPath;
    std::string m_targetName;
    // The name was typed by the user, so the link no longer fills it in.
    bool m_nameEdited = false;

    wxTextCtrl* m_link = nullptr;
    wxTextCtrl* m_name = nullptr;
    wxGauge* m_gauge = nullptr;
    wxStaticText* m_error = nullptr;
    wxButton* m_download = nullptr;
    wxButton* m_cancel = nullptr;

    wxWebSession m_session;
    wxWebRequest m_request;
    wxTimer m_progressTimer;
};
