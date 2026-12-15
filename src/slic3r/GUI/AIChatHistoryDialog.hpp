#pragma once

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "slic3r/Utils/AIChatArchive.hpp"

#include <algorithm>
#include <ctime>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <wx/control.h>
#include <wx/datetime.h>
#include <wx/dc.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/vlbox.h>
#include <wx/wupdlock.h>

namespace Slic3r::GUI {

class AIChatHistoryDialog final : public wxDialog
{
    using Chat = AIPrintAssistant::Archive::Chat;
    struct Row {
        Chat        chat;
        wxString    title;
        wxString    preview;
        wxString    source;
        wxString    stamp;
        std::string search;
    };

    static wxColour color(const char* light) { return StateColor::darkModeColorFor(wxColour(light)); }

    // Only the list needs a single line. Leave formatting intact in the transcript.
    static wxString excerpt(const std::string& text, bool markdown = false)
    {
        auto result = wxString::FromUTF8(text).Left(300);
        result.Replace("\r", " ");
        result.Replace("\n", " ");
        result.Replace("\t", " ");
        result.Trim().Trim(false);
        if (markdown) {
            result.Replace("**", "");
            result.Replace("`", "");
            while (result.StartsWith("#"))
                result = result.Mid(1);
        }
        while (result.Replace("  ", " ")) {}
        return result.Trim(false);
    }

    void load_rows()
    {
        const auto today = wxDateTime::Today();
        auto chats = AIPrintAssistant::Archive::list(m_folder);
        std::map<int64_t, unsigned> per_minute;
        for (const auto& chat : chats)
            ++per_minute[chat.updated / 60];

        for (auto& chat : chats) {
            Row row;
            row.title = excerpt(chat.entries.front().text);
            if (row.title.empty())
                row.title = _L("Image prompt");

            // Branches can share the same first prompt. Surface the latest question and answer together.
            const auto last = std::find_if(chat.entries.rbegin(), chat.entries.rend(), [](const auto& entry) { return entry.user; });
            if (last != chat.entries.rend() && &*last != &chat.entries.front()) {
                row.preview = excerpt(last->text);
                if (row.preview.empty())
                    row.preview = _L("Image prompt");
            }
            if (!chat.entries.back().user) {
                if (!row.preview.empty())
                    row.preview += wxString::FromUTF8("  ·  ");
                row.preview += excerpt(chat.entries.back().text, true);
            }
            row.source = wxString::FromUTF8(chat.provider) + wxString::FromUTF8("  ·  ") + wxString::FromUTF8(chat.model);
            if (row.preview.empty())
                row.preview = row.source;
            const wxDateTime time(static_cast<time_t>(chat.updated));
            // Repeated prompts can have similar replies. Preserve seconds when two chats share a minute.
            const auto clock = time.Format(per_minute[chat.updated / 60] > 1 ? "%H:%M:%S" : "%H:%M");
            if (time.IsSameDate(today))
                row.stamp = clock;
            else if (time.GetYear() == today.GetYear())
                row.stamp = time.Format("%b %d, ") + clock;
            else
                row.stamp = time.FormatISODate();

            row.search = row.source.Lower().utf8_string();
            for (const auto& entry : chat.entries) {
                row.search += '\n';
                row.search += wxString::FromUTF8(entry.text).Lower().utf8_string();
            }
            row.chat = std::move(chat);
            m_rows.push_back(std::move(row));
        }
    }

    class HistoryList final : public wxVListBox
    {
    public:
        explicit HistoryList(AIChatHistoryDialog* dialog)
            : wxVListBox(dialog, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_dialog(dialog)
        {
            SetName(_L("Chat history"));
            SetBackgroundColour(dialog->GetBackgroundColour());
            SetFont(Label::Head_14);
            m_title_height = GetCharHeight();
            SetFont(Label::Body_13);
            m_preview_height = GetCharHeight();
            Bind(wxEVT_MOTION, [this](wxMouseEvent& event) {
                set_hover(VirtualHitTest(event.GetY()));
                event.Skip();
            });
            Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& event) { set_hover(wxNOT_FOUND); event.Skip(); });
        }

        int row_height() const { return (std::max)(FromDIP(62), m_title_height + m_preview_height + FromDIP(24)); }

        void filter(const std::string& query)
        {
            wxWindowUpdateLocker lock(this);
            SetSelection(wxNOT_FOUND);
            set_hover(wxNOT_FOUND);
            m_visible.clear();
            for (size_t i = 0; i < m_dialog->m_rows.size(); ++i)
                if (query.empty() || m_dialog->m_rows[i].search.find(query) != std::string::npos)
                    m_visible.push_back(i);
            SetItemCount(m_visible.size());
            if (!m_visible.empty()) {
                ScrollToRow(0);
                SetSelection(0);
            }
            Refresh();
        }

        Row* selected() const
        {
            const int index = GetSelection();
            return index == wxNOT_FOUND ? nullptr : &m_dialog->m_rows[m_visible[index]];
        }

    private:
        AIChatHistoryDialog* m_dialog;
        std::vector<size_t>  m_visible;
        int                  m_title_height, m_preview_height;
        int                  m_hover = wxNOT_FOUND;

        void set_hover(int index)
        {
            if (index == m_hover)
                return;
            if (m_hover != wxNOT_FOUND)
                RefreshRow(m_hover);
            m_hover = index;
            if (index != wxNOT_FOUND)
                RefreshRow(index);
        }

        wxCoord OnMeasureItem(size_t) const override { return row_height(); }

        void OnDrawBackground(wxDC& dc, const wxRect& rect, size_t n) const override
        {
            const bool selected = IsSelected(n);
            if (!selected && m_hover != int(n))
                return;
            auto area = rect;
            area.Deflate(FromDIP(1), FromDIP(2));
            const bool dark = wxGetApp().dark_mode();
            dc.SetBrush(wxBrush(selected ? wxColour(dark ? "#223E3C" : "#E5F5F2") : color("#F8F8F8")));
            dc.SetPen(selected ? wxPen(wxColour(dark ? "#367B73" : "#94CEC5"), FromDIP(1)) : *wxTRANSPARENT_PEN);
            dc.DrawRoundedRectangle(area, FromDIP(7));
        }

        void OnDrawItem(wxDC& dc, const wxRect& rect, size_t n) const override
        {
            const auto& row = m_dialog->m_rows[m_visible[n]];
            const bool current = row.chat.id == m_dialog->m_current_id;
            const int pad = FromDIP(13);
            const int x = rect.x + pad;
            const int y = rect.y + (rect.height - m_title_height - m_preview_height - FromDIP(4)) / 2;
            const int width = rect.width - 2 * pad;
            dc.SetBackgroundMode(wxTRANSPARENT);
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(color("#6B6B6A"));
            const auto stamp = dc.GetTextExtent(row.stamp);
            dc.DrawText(row.stamp, x + width - stamp.x, y + (m_title_height - stamp.y) / 2);

            dc.SetFont(Label::Head_11);
            const wxString badge = _L("Current chat");
            const auto size = dc.GetTextExtent(badge);
            const int badge_width = size.x + FromDIP(12);
            const int limit = width - stamp.x - pad - (current ? badge_width + FromDIP(8) : 0);
            dc.SetFont(Label::Head_14);
            dc.SetTextForeground(color("#262E30"));
            const auto title = wxControl::Ellipsize(row.title, dc, wxELLIPSIZE_END, (std::max)(1, limit), 0);
            dc.DrawText(title, x, y);
            if (current) {
                const int left = x + dc.GetTextExtent(title).x + FromDIP(8);
                const int top = y + (m_title_height - size.y) / 2;
                const bool dark = wxGetApp().dark_mode();
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(wxColour(dark ? "#28514E" : "#C7ECE6")));
                dc.DrawRoundedRectangle(left, top - FromDIP(2), badge_width, size.y + FromDIP(4), FromDIP(5));
                dc.SetFont(Label::Head_11);
                dc.SetTextForeground(wxColour(dark ? "#9EE9DA" : "#00675B"));
                dc.DrawText(badge, left + FromDIP(6), top);
            }
            dc.SetFont(Label::Body_13);
            dc.SetTextForeground(color("#6B6B6A"));
            dc.DrawText(wxControl::Ellipsize(row.preview, dc, wxELLIPSIZE_END, width, 0), x, y + m_title_height + FromDIP(4));
        }
    };

public:
    AIChatHistoryDialog(wxWindow* parent, const std::string& folder, const std::string& current_id,
                        const std::function<void()>& on_current_deleted)
        : wxDialog(parent, wxID_ANY, _L("Chat history"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
          m_folder(folder), m_current_id(current_id), m_on_current_deleted(on_current_deleted)
    {
        load_rows();
        wxGetApp().UpdateDlgDarkUI(this);
        SetBackgroundColour(color("#FFFFFF"));
        SetForegroundColour(color("#262E30"));
        SetFont(Label::Body_13);
        const int gap = FromDIP(8);
        auto* body = new wxBoxSizer(wxVERTICAL);
        body->Add(search_box(), 0, wxEXPAND | wxBOTTOM, gap);
        m_list = new HistoryList(this);
        m_list->SetMinSize(wxSize(FromDIP(390), 2 * m_list->row_height()));
        body->Add(m_list, 1, wxEXPAND);
        m_empty_area = new wxPanel(this);
        m_empty_area->SetBackgroundColour(GetBackgroundColour());
        m_empty = new wxStaticText(m_empty_area, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER_HORIZONTAL | wxST_NO_AUTORESIZE);
        m_empty->SetFont(Label::Body_13);
        m_empty->SetMinSize(wxSize(1, m_empty->GetCharHeight() + FromDIP(4)));
        m_empty->SetForegroundColour(color("#6B6B6A"));
        auto* empty = new wxBoxSizer(wxVERTICAL);
        empty->AddStretchSpacer();
        empty->Add(m_empty, 0, wxEXPAND);
        empty->AddStretchSpacer();
        m_empty_area->SetSizer(empty);
        body->Add(m_empty_area, 1, wxEXPAND);
        m_empty_area->Hide();

        auto* rule = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(1, FromDIP(1)));
        rule->SetBackgroundColour(color("#F0F0F0"));
        body->Add(rule, 0, wxEXPAND | wxTOP | wxBOTTOM, gap);
        auto* details = new wxBoxSizer(wxHORIZONTAL);
        m_source = muted_label({});
        m_source->SetMinSize(wxSize(1, m_source->GetCharHeight() + FromDIP(2)));
        details->Add(m_source, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        auto* info = muted_label(_L("Text saved locally"));
        auto* icon = new wxStaticBitmap(this, wxID_ANY, create_scaled_bitmap("info", this, 14));
        const auto notice = _L("Only chat text is saved on this device. Images and project changes are not restored. "
                               "Continuing uses the current project and provider.");
        info->SetToolTip(notice);
        icon->SetToolTip(notice);
        details->Add(info, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap / 2);
        details->Add(icon, 0, wxALIGN_CENTER_VERTICAL);
        body->Add(details, 0, wxEXPAND | wxBOTTOM, 2 * gap);

        auto* actions = new wxBoxSizer(wxHORIZONTAL);
        m_delete = action(_L("Delete"), wxID_DELETE, ButtonStyle::Alert);
        actions->Add(m_delete, 0, wxALIGN_CENTER_VERTICAL);
        actions->AddStretchSpacer();
        auto* cancel = action(_L("Cancel"), wxID_CANCEL, ButtonStyle::Regular);
        actions->Add(cancel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        m_open = action(_L("Open"), wxID_OK, ButtonStyle::Confirm);
        actions->Add(m_open, 0, wxALIGN_CENTER_VERTICAL);
        body->Add(actions, 0, wxEXPAND);

        auto* outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(body, 1, wxEXPAND | wxALL, 2 * gap);
        SetSizerAndFit(outer);
        const auto area = wxDisplay(parent).GetClientArea().GetSize();
        const int rows = std::clamp(int(m_rows.size()), 3, 6);
        const int height = GetSize().y + (rows - 2) * m_list->row_height();
        SetSize((std::max)(GetSize().x, (std::min)(area.x - 2 * gap, FromDIP(570))),
                (std::max)(GetSize().y, (std::min)(area.y - 2 * gap, height)));
        CentreOnParent();

        m_search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { refresh(); });
        m_search->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { open_selected(); });
        m_list->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { open_selected(); });
        m_list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { update_actions(); });
        m_delete->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { delete_selected(); });
        m_open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { open_selected(); });
        cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) { on_key(event); });
        refresh();
        m_search->SetFocus();
    }

    std::optional<Chat> choose()
    {
        if (ShowModal() == wxID_OK) {
            auto* row = m_list->selected();
            if (row && row->chat.id != m_current_id)
                return std::move(row->chat);
        }
        return std::nullopt;
    }

private:
    std::string           m_folder;
    std::string           m_current_id;
    std::function<void()> m_on_current_deleted;
    std::vector<Row>      m_rows;
    wxTextCtrl*           m_search;
    wxStaticText*         m_hint;
    HistoryList*          m_list;
    wxStaticText*         m_source;
    wxStaticText*         m_empty;
    wxPanel*              m_empty_area;
    Button*               m_delete;
    Button*               m_open;

    wxStaticText* muted_label(const wxString& text)
    {
        auto* label = new wxStaticText(this, wxID_ANY, text, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
        label->SetFont(Label::Body_12);
        label->SetForegroundColour(color("#6B6B6A"));
        label->SetBackgroundColour(GetBackgroundColour());
        return label;
    }

    StaticBox* search_box()
    {
        auto* box = new StaticBox(this);
        box->SetCornerRadius(FromDIP(7));
        box->SetBackgroundColor(StateColor(wxColour("#F8F8F8")));
        box->SetBorderColorNormal(wxColour("#DBDBDB"));
        auto* line = new wxBoxSizer(wxHORIZONTAL);
        auto* icon = new wxStaticBitmap(box, wxID_ANY, create_scaled_bitmap("search", this, 16));
        icon->SetBackgroundColour(color("#F8F8F8"));
        line->Add(icon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(10));
        m_search = new wxTextCtrl(box, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxTE_PROCESS_ENTER);
        m_search->SetName(_L("Search chats"));
        m_search->SetFont(Label::Body_14);
        m_search->SetBackgroundColour(color("#F8F8F8"));
        m_search->SetForegroundColour(color("#262E30"));
        line->Add(m_search, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
        box->SetSizer(line);
        box->SetMinSize(FromDIP(wxSize(100, 38)));

        // A native Windows cue banner is hard to read in dark mode.
        m_hint = new wxStaticText(m_search, wxID_ANY, _L("Search messages, providers and models"), wxPoint(FromDIP(2), 0));
        m_hint->SetFont(m_search->GetFont());
        m_hint->SetBackgroundColour(m_search->GetBackgroundColour());
        m_hint->SetForegroundColour(color("#6B6B6A"));
        m_hint->SetSize(m_hint->GetBestSize());
        m_hint->Raise();
        wxWindow* parts[] = {box, icon, m_hint};
        for (auto* part : parts)
            part->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { m_search->SetFocus(); });
        m_search->Bind(wxEVT_SET_FOCUS, [box](wxFocusEvent& e) { box->SetBorderColorNormal(wxColour("#009688")); e.Skip(); });
        m_search->Bind(wxEVT_KILL_FOCUS, [box](wxFocusEvent& e) { box->SetBorderColorNormal(wxColour("#DBDBDB")); e.Skip(); });
        return box;
    }

    Button* action(const wxString& label, wxWindowID id, ButtonStyle style)
    {
        auto* button = new Button(this, label, {}, 0, 0, id);
        button->SetStyle(style, ButtonType::Choice);
        button->SetFont(Label::Body_13);
        button->SetMinSize(FromDIP(wxSize(78, 32)));
        button->SetPaddingSize(FromDIP(wxSize(12, 5)));
        button->SetCornerRadius(FromDIP(6));
        if (style == ButtonStyle::Confirm) {
            button->SetBackgroundColor(StateColor(std::make_pair(wxColour("#F0F0F1"), int(StateColor::Disabled)),
                                                   std::make_pair(wxColour("#26A69A"), int(StateColor::Hovered)),
                                                   std::make_pair(wxColour("#009688"), int(StateColor::Normal))));
            button->SetBorderColor(StateColor(std::make_pair(wxColour("#F0F0F1"), int(StateColor::Disabled)),
                                               std::make_pair(wxColour("#009688"), int(StateColor::Normal))));
        } else {
            const bool remove = style == ButtonStyle::Alert;
            button->SetBorderColor(StateColor(std::make_pair(wxColour("#009688"), int(StateColor::Focused)),
                                               std::make_pair(wxColour(remove ? "#FFFFFF" : "#DBDBDB"), int(StateColor::Normal))));
            button->SetBackgroundColor(StateColor(std::make_pair(wxColour(remove ? "#FDE8E8" : "#F1F1F1"), int(StateColor::Hovered)),
                                                   std::make_pair(wxColour("#FFFFFF"), int(StateColor::Normal))));
            button->SetTextColor(StateColor(std::make_pair(wxColour("#6B6B6A"), int(StateColor::Disabled)),
                                             std::make_pair(wxColour(remove ? "#D32F2F" : "#262E30"), int(StateColor::Normal))));
        }
        return button;
    }

    void on_key(wxKeyEvent& event)
    {
        const int key = event.GetKeyCode();
        if (key == WXK_ESCAPE) {
            EndModal(wxID_CANCEL);
        } else if (m_list->HasFocus() && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
            open_selected();
        } else if (m_search->HasFocus() && m_list->GetItemCount() && (key == WXK_DOWN || key == WXK_UP)) {
            const int index = m_list->GetSelection() + (key == WXK_DOWN ? 1 : -1);
            m_list->SetSelection(std::clamp(index, 0, int(m_list->GetItemCount()) - 1));
            update_actions();
        } else {
            event.Skip();
        }
    }

    void update_actions()
    {
        const auto* row = m_list->selected();
        m_delete->Enable(row != nullptr);
        m_open->Enable(row != nullptr);
        m_source->SetLabelText(row ? row->source : wxString());
        if (row)
            m_source->SetToolTip(row->source + "\n" + wxDateTime(static_cast<time_t>(row->chat.updated)).Format("%c"));
        else
            m_source->UnsetToolTip();
    }

    void refresh()
    {
        m_hint->Show(m_search->IsEmpty());
        m_list->filter(m_search->GetValue().Trim().Trim(false).Lower().utf8_string());
        const bool empty = m_list->GetItemCount() == 0;
        m_empty->SetLabel(m_rows.empty() ? _L("No saved chats yet.") : _L("No matching chats."));
        m_empty_area->Show(empty);
        m_list->Show(!empty);
        update_actions();
        Layout();
    }

    void open_selected()
    {
        if (m_list->selected())
            EndModal(wxID_OK);
    }

    void delete_selected()
    {
        auto* row = m_list->selected();
        if (!row)
            return;
        const bool current = row->chat.id == m_current_id;
        const wxString prompt = current ? _L("Delete the current chat and start a new one? This cannot be undone.") :
                                          _L("Delete this saved chat? This cannot be undone.");
        if (wxMessageBox(prompt + "\n\n" + row->title.Left(120), _L("Delete chat"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES)
            return;
        try {
            AIPrintAssistant::Archive::remove(m_folder, row->chat.id);
        } catch (const std::exception&) {
            wxMessageBox(_L("Could not delete the saved chat."), _L("Chat history"), wxOK | wxICON_ERROR, this);
            return;
        }
        if (current) {
            m_current_id.clear();
            if (m_on_current_deleted)
                m_on_current_deleted();
        }
        m_rows.erase(m_rows.begin() + (row - m_rows.data()));
        refresh();
    }
};

inline std::optional<AIPrintAssistant::Archive::Chat>
choose_chat_history(wxWindow* parent, const std::string& folder, const std::string& current_id,
                    const std::function<void()>& on_current_deleted)
{
    try {
        AIChatHistoryDialog dialog(parent, folder, current_id, on_current_deleted);
        return dialog.choose();
    } catch (const std::exception&) {
        wxMessageBox(_L("Could not load chat history."), _L("Chat history"), wxOK | wxICON_ERROR, parent);
        return std::nullopt;
    }
}

} // namespace Slic3r::GUI
