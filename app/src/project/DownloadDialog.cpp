#include "project/DownloadDialog.h"

#include "project/LinkDownload.h"

#include <wx/button.h>
#include <wx/gauge.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

#include <system_error>

namespace fs = std::filesystem;

namespace
{
constexpr int kBorder = 10;
constexpr int kFieldWidth = 460;
constexpr int kProgressIntervalMs = 100;
constexpr int kGaugeRange = 100;

wxString toWx(const fs::path& path)
{
#ifdef _WIN32
    return wxString(path.wstring());
#else
    return wxString::FromUTF8(path.string());
#endif
}

fs::path toPath(const wxString& text)
{
#ifdef _WIN32
    return fs::path(text.ToStdWstring());
#else
    return fs::path(text.utf8_string());
#endif
}

wxString trimmed(wxString text)
{
    text.Trim(true);
    text.Trim(false);
    return text;
}
} // namespace

DownloadDialog::DownloadDialog(wxWindow* parent, const fs::path& folder)
    : wxDialog(parent, wxID_ANY, "Open Link"), m_folder(folder), m_session(wxWebSession::New()),
      m_progressTimer(this)
{
    m_link = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition,
                            wxSize(FromDIP(kFieldWidth), -1));
    m_name = new wxTextCtrl(this, wxID_ANY);
    auto* destination = new wxStaticText(this, wxID_ANY, toWx(folder), wxDefaultPosition,
                                         wxDefaultSize,
                                         wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_MIDDLE);
    destination->SetToolTip(toWx(folder));

    auto* fields = new wxFlexGridSizer(2, FromDIP(kBorder), FromDIP(kBorder));
    fields->AddGrowableCol(1);
    const auto label = wxSizerFlags().CentreVertical();
    fields->Add(new wxStaticText(this, wxID_ANY, "&Link:"), label);
    fields->Add(m_link, wxSizerFlags().Expand());
    fields->Add(new wxStaticText(this, wxID_ANY, "File &name:"), label);
    fields->Add(m_name, wxSizerFlags().Expand());
    fields->Add(new wxStaticText(this, wxID_ANY, "Save to:"), label);
    fields->Add(destination, wxSizerFlags().Expand());

    m_gauge = new wxGauge(this, wxID_ANY, kGaugeRange);

    m_error = new wxStaticText(this, wxID_ANY, "");
    m_error->SetForegroundColour(wxColour(192, 0, 0));
    m_error->Hide();

    m_download = new wxButton(this, wxID_OK, "&Download");
    m_download->SetDefault();
    auto* buttons = new wxStdDialogButtonSizer();
    buttons->AddButton(m_download);
    m_cancel = new wxButton(this, wxID_CANCEL);
    buttons->AddButton(m_cancel);
    buttons->Realize();

    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(fields, wxSizerFlags().Expand().Border(wxALL, FromDIP(kBorder)));
    sizer->Add(m_gauge, wxSizerFlags().Expand().Border(wxLEFT | wxRIGHT, FromDIP(kBorder)));
    sizer->Add(m_error, wxSizerFlags().Expand().Border(wxLEFT | wxRIGHT | wxTOP, FromDIP(kBorder)));
    sizer->Add(buttons, wxSizerFlags().Expand().Border(wxALL, FromDIP(kBorder)));
    SetSizerAndFit(sizer);
    CentreOnParent();

    // The window's close button and Esc arrive as this button too, so a running
    // download is always cancelled before the dialog can end.
    SetEscapeId(wxID_CANCEL);
    m_link->Bind(wxEVT_TEXT, &DownloadDialog::onLinkChanged, this);
    m_name->Bind(wxEVT_TEXT, &DownloadDialog::onNameChanged, this);
    Bind(wxEVT_BUTTON, &DownloadDialog::onDownload, this, wxID_OK);
    Bind(wxEVT_BUTTON, &DownloadDialog::onCancel, this, wxID_CANCEL);
    Bind(wxEVT_WEBREQUEST_STATE, &DownloadDialog::onRequestState, this);
    Bind(wxEVT_TIMER, &DownloadDialog::onProgressTimer, this, m_progressTimer.GetId());

    if (m_session.IsOpened())
        m_session.SetTempDir(toWx(folder));
    updateControls();
    m_link->SetFocus();
}

bool DownloadDialog::downloading() const
{
    return m_request.IsOk();
}

void DownloadDialog::updateControls()
{
    const bool busy = downloading();
    m_link->Enable(!busy);
    m_name->Enable(!busy);
    m_download->Enable(!busy && !trimmed(m_link->GetValue()).empty()
                       && !trimmed(m_name->GetValue()).empty());
}

void DownloadDialog::showError(const wxString& message)
{
    m_error->SetLabel(message);
    // Wrapped to the fields' width, so the dialog only changes height.
    m_error->Wrap(m_gauge->GetSize().GetWidth());
    m_error->Show(!message.empty());
    GetSizer()->SetSizeHints(this);
    Layout();
}

void DownloadDialog::onLinkChanged(wxCommandEvent& /*event*/)
{
    if (m_error->IsShown())
        showError("");
    if (!m_nameEdited)
        m_name->ChangeValue(
            wxString::FromUTF8(fileNameFromUrl(trimmed(m_link->GetValue()).utf8_string())));
    updateControls();
}

void DownloadDialog::onNameChanged(wxCommandEvent& /*event*/)
{
    if (m_error->IsShown())
        showError("");
    // Clearing the name hands it back to the link.
    m_nameEdited = !m_name->GetValue().empty();
    updateControls();
}

void DownloadDialog::onDownload(wxCommandEvent& /*event*/)
{
    const std::string url = trimmed(m_link->GetValue()).utf8_string();
    if (!isDownloadableUrl(url)) {
        showError("Enter a link that starts with http:// or https://.");
        return;
    }
    const FileNameCheck check = checkFileName(m_name->GetValue().utf8_string(), m_folder);
    if (!check.error.empty()) {
        showError(wxString::FromUTF8(check.error));
        return;
    }
    if (!m_session.IsOpened()) {
        showError("Downloads are not available on this system.");
        return;
    }

    m_targetName = check.name;
    m_name->ChangeValue(wxString::FromUTF8(check.name));
    showError("");
    m_request = m_session.CreateRequest(this, wxString::FromUTF8(url));
    if (!m_request.IsOk()) {
        showError("Could not start the download.");
        return;
    }
    m_request.SetStorage(wxWebRequest::Storage_File);
    m_request.Start();
    m_gauge->SetValue(0);
    m_progressTimer.Start(kProgressIntervalMs);
    updateControls();
    // The fields are now disabled. Esc needs focus inside the dialog to work.
    m_cancel->SetFocus();
}

void DownloadDialog::onCancel(wxCommandEvent& event)
{
    if (downloading())
        m_request.Cancel(); // ends in onRequestState with State_Cancelled
    else
        event.Skip();
}

void DownloadDialog::onProgressTimer(wxTimerEvent& /*event*/)
{
    if (!downloading())
        return;
    const wxFileOffset expected = m_request.GetBytesExpectedToReceive();
    if (expected > 0)
        m_gauge->SetValue(static_cast<int>(m_request.GetBytesReceived() * kGaugeRange / expected));
    else
        m_gauge->Pulse();
}

wxString DownloadDialog::finish(const wxString& tempFile)
{
    const fs::path temp = toPath(tempFile);
    if (!looksLikePdf(temp)) {
        if (looksLikeHtml(temp))
            return "This link opened a web page, not a PDF. Share pages and pages behind a login "
                   "can't be downloaded. Use a direct link to the file.";
        return "This link did not return a PDF.";
    }
    // The folder may have gained this name while the download ran.
    const FileNameCheck check = checkFileName(m_targetName, m_folder);
    if (!check.error.empty())
        return wxString::FromUTF8(check.error);

    const fs::path target = m_folder / fs::path(std::u8string(check.name.begin(), check.name.end()));
    std::error_code ec;
    fs::rename(temp, target, ec);
    if (ec)
        return wxString::Format("Could not save the file: %s.", wxString::FromUTF8(ec.message()));
    // The temp file is private to the user. The saved file is an ordinary one.
    fs::permissions(target,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read
                        | fs::perms::others_read,
                    ec);
    m_savedPath = target;
    return {};
}

void DownloadDialog::onRequestState(wxWebRequestEvent& event)
{
    wxString error;
    switch (event.GetState()) {
    case wxWebRequest::State_Completed:
        error = finish(event.GetDataFile());
        break;
    case wxWebRequest::State_Failed: {
        const wxWebResponse response = event.GetResponse();
        if (response.IsOk() && response.GetStatus() >= 400)
            error = wxString::Format("The server returned error %d.", response.GetStatus());
        else
            error = event.GetErrorDescription();
        if (error.empty())
            error = "The download failed.";
        break;
    }
    case wxWebRequest::State_Unauthorized:
        // The request waits for credentials until it is cancelled. Cancelling
        // brings this handler back with State_Cancelled, which keeps the error
        // shown here.
        showError("This link needs a login, so it can't be downloaded. Use a public link.");
        m_request.Cancel();
        return;
    case wxWebRequest::State_Cancelled:
        break;
    case wxWebRequest::State_Idle:
    case wxWebRequest::State_Active:
        return;
    }

    // Releasing the request deletes its temp file if it is still there.
    m_progressTimer.Stop();
    m_request = wxWebRequest();
    m_gauge->SetValue(0);
    updateControls();
    if (!m_savedPath.empty()) {
        EndModal(wxID_OK);
        return;
    }
    if (!error.empty())
        showError(error);
    // The field lost focus when it was disabled.
    m_link->SetFocus();
}
