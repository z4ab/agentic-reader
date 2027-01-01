#pragma once

#include <wx/event.h>

// Sent by PdfView when its current page (the page with the most visible area)
// changes. GetInt() is the new 0-based page.
wxDECLARE_EVENT(EVT_PDF_PAGE_CHANGED, wxCommandEvent);

// Sent by PdfView when its zoom changes. Read the new value from PdfView::zoom().
wxDECLARE_EVENT(EVT_PDF_ZOOM_CHANGED, wxCommandEvent);

// Sent by PdfView when the user switches layout mode (PdfView::setLayoutMode).
// GetInt() is the new LayoutMode. Not sent when the layout is set on open.
wxDECLARE_EVENT(EVT_PDF_LAYOUT_CHANGED, wxCommandEvent);

// Queued by PdfView when files are dropped on it. GetString() is the first
// dropped path. Queued rather than processed, so the drop finishes before the
// handler opens dialogs.
wxDECLARE_EVENT(EVT_PDF_FILE_DROPPED, wxCommandEvent);

// Sent by PdfView whenever its text selection changes, including when it is
// cleared. Read the new value from PdfView::selection().
wxDECLARE_EVENT(EVT_PDF_SELECTION_CHANGED, wxCommandEvent);

// Sent by PdfView when the last missing page of its selection was loaded, so
// PdfView::selection() now holds all of the text. The selection itself is the
// same. Not sent for a selection whose pages were all loaded when it was made.
wxDECLARE_EVENT(EVT_PDF_SELECTION_LOADED, wxCommandEvent);

// Sent by PdfView whenever its find state changes: a new or ended search, more
// matches found, the search finished, or another current match. Read the new
// state from PdfView::findQuery(), findCurrent(), findTotal() and findDone().
wxDECLARE_EVENT(EVT_PDF_FIND_CHANGED, wxCommandEvent);
