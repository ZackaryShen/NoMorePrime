#pragma once

#ifdef _WIN32
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/Label.hpp"
#include "slic3r/Utils/AIMcpClientPolicy.hpp"
#include "slic3r/Utils/AIPrintAssistantChat.hpp"
#include <nlohmann/json.hpp>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dialog.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/process.h>
#include <wx/sizer.h>
#include <wx/statline.h>
#include <wx/stattext.h>
#include <wx/stdpaths.h>
#include <wx/stream.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/tokenzr.h>
#include <wx/utils.h>
#include <wx/weakref.h>
#include <windows.h>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace Slic3r::GUI::mcp_setup {

enum class Client { Codex, Claude, OpenCode, OpenCodeLegacy, Harness, Generic, VSCode };
inline constexpr char server[] = "snapmaker-orca";

// The same rules apply to both transports. A standalone permissions copy
// must never include the server's credentials or replace its registration.
inline std::string recommended_permissions(Client client)
{
    using namespace AIPrintAssistant;
    if (client == Client::Codex)
        return McpClientPolicy::codex_toml(shared_tool_registry(), server);
    if (client == Client::Claude)
        return McpClientPolicy::claude_settings(shared_tool_registry(), server);
    return {};
}

// Keep paths and tokens in quoted data, including the TOML strings and YAML scalars.
inline std::string config(Client client, const std::string& bridge, bool launch, const std::string& token, int port)
{
    const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/mcp";
    using json = nlohmann::json;
    const bool http = !token.empty();
    const std::string bearer = "Bearer " + token;
    const json headers = {{"Authorization", bearer}};
    auto args = json::array({"--stdio"});
    if (launch)
        args.push_back("--launch");
    if (client == Client::Codex) {
        std::string text = "[mcp_servers." + std::string(server) + "]\n";
        if (http)
            text += "url = " + json(url).dump() + "\nhttp_headers = { Authorization = " + json(bearer).dump() + " }\n";
        else
            text += "command = " + json(bridge).dump() + "\nargs = " + args.dump() + "\n";
        return text + recommended_permissions(client);
    }
    if (client == Client::Harness) {
        std::string text = "- id: mcp-snapmaker-orca\n  name: '@deepseek-ai/dsh-mcp-client'\n  config:\n    serverName: snapmaker-orca\n";
        if (http)
            return text + "    transport: streamable-http\n    url: " + json(url).dump() +
                   "\n    headers:\n      Authorization: " + json(bearer).dump() + "\n";
        return text + "    transport: stdio\n    command: " + json(bridge).dump() + "\n    args: " + args.dump() + "\n";
    }
    json entry = json::object();
    if (http) {
        entry = {{"type", "http"}, {"url", url}, {"headers", headers}};
    } else {
        entry = {{"command", bridge}, {"args", args}};
        if (client != Client::Generic)
            entry["type"] = "stdio";
    }
    json result;
    if (client == Client::OpenCode || client == Client::OpenCodeLegacy) {
        if (http) {
            entry["type"] = "remote";
            entry["oauth"] = false;
        } else {
            args.insert(args.begin(), bridge);
            entry = {{"type", "local"}, {"command", args}};
        }
        // OpenCode 2 nests the previously flat MCP entries under servers.
        auto& mcp = result["mcp"];
        (client == Client::OpenCode ? mcp["servers"] : mcp)[server] = entry;
    } else
        result[client == Client::VSCode ? "servers" : "mcpServers"][server] = entry;
    return result.dump(2) + "\n";
}

inline wxString destination(Client client, bool permissions = false)
{
    if (permissions && client == Client::Codex)
        return _L("Merge these rules into [mcp_servers.snapmaker-orca] in config.toml. Keep stricter rules in place.");
    if (permissions && client == Client::Claude)
        return _L("Add these entries to permissions.ask in ~/.claude/settings.json. Keep your existing rules.");
    switch (client) {
    case Client::Codex:          return _L("Merge the server and permissions into your Codex config.toml. Keep stricter rules in place.");
    case Client::Claude:         return _L("Merge the server into your private Claude Code mcpServers. Copy permissions separately.");
    case Client::OpenCode:       return _L("Merge this server into mcp.servers in opencode.json.");
    case Client::OpenCodeLegacy: return _L("Merge this server into mcp in opencode.json.");
    case Client::Harness:        return _L("Add this plugin entry to the DeepSeek Harness YAML configuration.");
    case Client::VSCode:         return _L("Merge this server into servers in your VS Code user mcp.json.");
    default:                     return _L("Merge this entry into your client's mcpServers object.");
    }
}

inline bool copy_text(const wxString& text)
{
    wxClipboardLocker lock;
    if (!lock)
        return false;
    return wxTheClipboard->SetData(new wxTextDataObject(text));
}

// Publish the opt-out marker before the bearer token. Never fall back to a
// regular text copy if Windows cannot exclude it from history and cloud sync.
inline bool copy_private_text(wxWindow* owner, const wxString& text)
{
    const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    const auto value = text.ToStdWstring();
    if (!exclude || !OpenClipboard(reinterpret_cast<HWND>(owner->GetHandle())))
        return false;
    const auto put = [](UINT format, const void* data, size_t size) {
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
        if (!memory)
            return false;
        if (void* dest = GlobalLock(memory)) {
            std::memcpy(dest, data, size);
            GlobalUnlock(memory);
            if (SetClipboardData(format, memory))
                return true; // Windows owns the handle.
        }
        GlobalFree(memory);
        return false;
    };
    const DWORD marker = 1;
    const bool copied = EmptyClipboard() && put(exclude, &marker, sizeof(marker)) &&
                        put(CF_UNICODETEXT, value.c_str(), (value.size() + 1) * sizeof(wchar_t));
    CloseClipboard();
    return copied;
}

// Only launch an absolute executable from PATH. Never run a shell, a script
// from a project directory or a client command supplied by the open model.
inline wxString executable(const wxString& name)
{
    wxString path;
    wxGetEnv("PATH", &path);
    wxStringTokenizer dirs(path, ";");
    while (dirs.HasMoreTokens()) {
        wxString dir = dirs.GetNextToken().Trim().Trim(false);
        if (dir.StartsWith("\"") && dir.EndsWith("\"") && dir.size() > 1)
            dir = dir.Mid(1, dir.size() - 2);
        if (dir.size() < 3 || dir[1] != ':' || (dir[2] != '\\' && dir[2] != '/') || dir.Contains("\""))
            continue;
        const wxFileName file(dir, name);
        if (file.FileExists())
            return file.GetFullPath();
    }
    return {};
}

// A CLI can take time to start. Drain both pipes without blocking wx or
// displaying potentially sensitive client output. The process owns itself
// until termination, even when the user has already closed the dialog.
class ClientProcess final : public wxProcess
{
    using Done = std::function<void(int, const std::string&)>;
    wxTimer     m_timer{this};
    Done        m_done;
    std::string m_out;

    void drain()
    {
        for (auto* stream : {GetInputStream(), GetErrorStream()}) {
            char buffer[8192];
            for (int n = 0; stream && n < 64 && stream->CanRead(); ++n) {
                const auto bytes = stream->Read(buffer, sizeof(buffer)).LastRead();
                if (!bytes)
                    break;
                if (stream == GetInputStream() && m_out.size() <= 1024 * 1024)
                    m_out.append(buffer, bytes);
            }
        }
    }
    void OnTerminate(int, int status) override
    {
        std::unique_ptr<ClientProcess> self(this);
        m_timer.Stop();
        drain();
        m_done(status, m_out);
    }
public:
    static bool run(const wxString& command, Done done)
    {
        auto task = std::make_unique<ClientProcess>();
        task->Redirect();
        task->m_done = std::move(done);
        task->Bind(wxEVT_TIMER, [p = task.get()](wxTimerEvent&) { p->drain(); });
        wxExecuteEnv env;
        env.cwd = wxGetHomeDir();
        wxLogNull quiet;
        if (!task->m_timer.Start(60) || wxExecute(command, wxEXEC_ASYNC | wxEXEC_HIDE_CONSOLE, task.get(), &env) <= 0)
            return false;
        task->CloseOutput();
        task.release();
        return true;
    }
};

enum class Registration { Available, Exists, Unknown };

inline Registration codex_registration(const std::string& output)
{
    if (output.size() > 1024 * 1024)
        return Registration::Unknown;
    const auto list = nlohmann::json::parse(output, nullptr, false);
    if (!list.is_array())
        return Registration::Unknown;
    for (const auto& item : list) {
        if (!item.is_object() || !item.contains("name") || !item["name"].is_string())
            return Registration::Unknown;
        const auto& name = item["name"].get_ref<const std::string&>();
        if (name.empty())
            return Registration::Unknown;
        if (wxString::FromUTF8(name).CmpNoCase(server) == 0)
            return Registration::Exists;
    }
    return Registration::Available;
}

class Dialog final : public wxDialog
{
    // The modal caller owns this token. Disabling HTTP while a confirmation
    // is open clears the token and must prevent copying the stale credential.
    const int m_port;
    const std::string& m_token;
    wxFileName m_bridge, m_catalog, m_skill;
    wxChoice *m_client, *m_transport;
    wxCheckBox *m_launch, *m_permissions;
    wxTextCtrl* m_preview;
    wxStaticText *m_help, *m_status;
    wxButton *m_install, *m_copy;

    Client client() const { return static_cast<Client>(m_client->GetSelection()); }
    bool http() const { return m_transport->GetSelection() == 1; }
    bool supports_permissions() const { return client() == Client::Codex || client() == Client::Claude; }
    bool showing_permissions() const { return supports_permissions() && m_permissions->GetValue(); }
    bool available() const
    {
        if (http())
            return !m_token.empty();
        if (!m_bridge.FileExists() || !m_catalog.FileExists())
            return false;
        const auto size = m_catalog.GetSize();
        return size != wxInvalidSize && size.GetValue() > 0 && size.GetValue() <= 2 * 1024 * 1024;
    }
    wxString snippet(bool reveal) const
    {
        if (showing_permissions())
            return wxString::FromUTF8(recommended_permissions(client()));
        const std::string path = m_bridge.GetFullPath().ToUTF8().data();
        return wxString::FromUTF8(config(client(), path, m_launch->GetValue(), http() ? (reveal ? m_token : "<hidden>") : "", m_port));
    }
    void status(const wxString& message)
    {
        m_status->SetLabelText(message);
        m_status->Wrap(FromDIP(550));
        Layout();
    }
    void update()
    {
        const bool permissions = showing_permissions();
        const bool ready = permissions || available();
        m_permissions->Show(supports_permissions());
        m_install->Enable(ready && !permissions && !http() && supports_permissions());
        m_launch->Enable(!http() && !permissions);
        m_copy->SetLabelText(permissions ? _L("Copy permissions") : _L("Copy configuration"));
        m_copy->Enable(ready);
        m_preview->SetName(permissions ? _L("Recommended permissions") : _L("Client configuration"));
        m_preview->ChangeValue(ready ? snippet(false) : wxString());
        m_help->SetLabelText(destination(client(), permissions));
        m_help->Wrap(FromDIP(550));
        if (permissions)
            status(_L("These rules request approval for sensitive actions. Your client's settings and mode affect when it asks."));
        else if (!ready && http())
            status(_L("HTTP is no longer enabled. Reopen setup after enabling HTTP."));
        else if (!ready)
            status(_L("The MCP installation is incomplete. Check snapmaker-orca-mcp.exe and tools.json beside the slicer executable."));
        else if (http())
            status(_L("Treat copied HTTP settings as a secret. They grant access while HTTP is enabled."));
        else
            status(_L("Enable MCP in Assistant settings to grant access. Automatic startup still requires your approval."));
    }
    void copy_config()
    {
        if (showing_permissions()) {
            status(copy_text(snippet(false)) ? _L("Permissions copied. Merge them with your existing rules and reload the client.") :
                                               _L("Could not copy to the clipboard. Try again."));
            return;
        }
        if (!available())
            return update();
        if (http() && wxMessageBox(_L("Treat copied HTTP settings as a secret. They grant access while HTTP is enabled.") +
                                  "\n\n" + _L("Copy the configuration including its access token to the clipboard?"),
                                  _L("Copy HTTP configuration"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES)
            return;
        if (!available())
            return update();
        const auto text = snippet(true);
        if (!(http() ? copy_private_text(this, text) : copy_text(text)))
            status(_L("Could not copy to the clipboard. Try again."));
        else
            status(http() ? _L("Copied with the access token. Keep it private and clear the clipboard after use.") :
                            _L("Configuration copied. Merge it with your existing settings and reload the client."));
    }
    void busy(bool running)
    {
        m_client->Enable(!running);
        m_transport->Enable(!running && !m_token.empty());
        m_permissions->Enable(!running);
        m_copy->Enable(!running);
        m_launch->Enable(!running);
        m_install->Enable(!running);
    }
    void run_cli(const wxString& command, const wxString& next = {})
    {
        busy(true);
        status(next.empty() ? _L("Registering the server with the client…") : _L("Checking existing Codex registrations…"));
        wxWeakRef<Dialog> dialog(this);
        const bool started = ClientProcess::run(command, [dialog, next](int code, const std::string& out) {
            if (!dialog || !dialog->IsModal())
                return;
            dialog->busy(false);
            if (!next.empty()) {
                // Codex add can replace an existing entry. Fail closed if its
                // client does not support a machine-readable list.
                const auto state = code == 0 ? codex_registration(out) : Registration::Unknown;
                if (state == Registration::Exists)
                    dialog->status(_L("Codex already has a snapmaker-orca entry. To change its path or launch options, use Copy configuration, update that entry and restart Codex."));
                else if (state == Registration::Unknown)
                    dialog->status(_L("Could not verify the Codex server list. No changes were made. Use Copy configuration."));
                else
                    dialog->run_cli(next);
            } else if (code != 0 || out.find("was not saved") != std::string::npos)
                dialog->status(_L("Registration failed. Use Copy configuration to add or update the snapmaker-orca entry, then restart the client."));
            else {
                dialog->m_permissions->SetValue(true);
                dialog->update();
                dialog->status(_L("Server registered. Review and merge these rules. Reload the client and enable MCP in Assistant settings."));
            }
        });
        if (!started) {
            busy(false);
            status(_L("Could not start the client CLI. Check its installation or use Copy configuration."));
        }
    }
    void install()
    {
        if (!m_install->IsEnabled())
            return;
        if (http() || !supports_permissions() || m_permissions->GetValue() || !available())
            return update();
        const bool codex = client() == Client::Codex;
        const auto exe = executable(codex ? "codex.exe" : "claude.exe");
        if (exe.empty()) {
            status(_L("The client executable was not found on PATH. Install its CLI or use Copy configuration."));
            return;
        }
        const auto cli = "\"" + exe + "\"";
        const auto add = cli + (codex ? " mcp add " : " mcp add --transport stdio --scope user ") +
                         server + " -- \"" + m_bridge.GetFullPath() + "\" --stdio" + (m_launch->GetValue() ? " --launch" : "");
        const wxString check = codex ? cli + " mcp list --json" : wxString();
        auto prompt = _L("Register snapmaker-orca for your user account across projects? Only proceed if you trust this client executable.");
        prompt += "\n\n" + _L("The installer registers the server only. You can review and merge the recommended permissions afterward.");
        if (codex)
            prompt += "\n\n" + check;
        prompt += "\n\n" + add;
        if (wxMessageBox(prompt, _L("Install MCP server"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES)
            return;
        // Claude Code's user-scoped add rejects duplicate names.
        if (codex)
            run_cli(check, add);
        else
            run_cli(add);
    }
public:
    Dialog(wxWindow* parent, const std::string& token, int port)
        : wxDialog(parent, wxID_ANY, _L("Set up MCP"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
          m_port(port), m_token(token)
    {
        const auto folder = wxFileName(wxStandardPaths::Get().GetExecutablePath()).GetPath();
        m_bridge.Assign(folder, "snapmaker-orca-mcp.exe");
        m_catalog.Assign(folder, "tools.json");
        m_skill.Assign(folder, "SKILL.md");
        m_skill.AppendDir("skills");
        m_skill.AppendDir(server);
        SetFont(Label::Body_13);
        const int gap = FromDIP(8);
        auto* body = new wxBoxSizer(wxVERTICAL);
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(new Label(this, Label::Body_13, _L("Client")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        m_client = new wxChoice(this, wxID_ANY);
        m_client->SetName(_L("Client"));
        for (const auto* name : {"Codex", "Claude Code", "OpenCode (v2)", "OpenCode (v1)", "DeepSeek Harness"})
            m_client->Append(name);
        m_client->Append(_L("Generic JSON"));
        m_client->Append("VS Code");
        m_client->SetSelection(0);
        row->Add(m_client, 1, wxRIGHT, 2 * gap);
        row->Add(new Label(this, Label::Body_13, _L("Transport")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        m_transport = new wxChoice(this, wxID_ANY);
        m_transport->SetName(_L("Transport"));
        m_transport->Append(_L("Local process (stdio)"));
        if (!token.empty())
            m_transport->Append("HTTP");
        m_transport->SetSelection(token.empty() ? 0 : 1);
        m_transport->Enable(!token.empty());
        row->Add(m_transport, 1);
        body->Add(row, 0, wxEXPAND | wxBOTTOM, gap);
        m_launch = new wxCheckBox(this, wxID_ANY, _L("Start the slicer on the first tool call"));
        m_launch->SetValue(false);
        m_permissions = new wxCheckBox(this, wxID_ANY, _L("Show recommended permissions"));
        row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(m_launch, 0, wxRIGHT, 2 * gap);
        row->Add(m_permissions);
        body->Add(row, 0, wxBOTTOM, gap);
        m_help = new wxStaticText(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
        m_help->SetMinSize(FromDIP(wxSize(550, 36)));
        body->Add(m_help, 0, wxEXPAND);
        m_preview = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(550, 194)),
                                   wxTE_READONLY | wxTE_MULTILINE | wxTE_CHARWRAP);
        body->Add(m_preview, 1, wxEXPAND | wxBOTTOM, gap);
        row = new wxBoxSizer(wxHORIZONTAL);
        m_copy = new wxButton(this, wxID_ANY, _L("Copy configuration"));
        m_install = new wxButton(this, wxID_ANY, _L("Install for this user…"));
        row->Add(m_copy, 0, wxRIGHT, gap);
        row->Add(m_install);
        if (!token.empty()) {
            auto* reset = new wxButton(this, wxID_ANY, _L("Reset HTTP token"));
            row->AddStretchSpacer();
            row->Add(reset, 0, wxLEFT, gap);
            reset->Bind(wxEVT_UPDATE_UI, [this](wxUpdateUIEvent& event) { event.Show(!m_token.empty()); });
            reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
                if (!m_token.empty() &&
                    wxMessageBox(_L("Reset the HTTP token and end this session? All HTTP clients will need a new configuration."),
                                 _L("Reset HTTP token"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES &&
                    !m_token.empty())
                    EndModal(wxID_DELETE);
            });
        }
        body->Add(row, 0, wxBOTTOM, gap);
        body->Add(new wxStaticLine(this), 0, wxEXPAND | wxBOTTOM, gap);
        body->Add(new Label(this, Label::Head_14, _L("Assistant skill (optional)")), 0, wxBOTTOM, gap);
        auto* hint = new wxStaticText(this, wxID_ANY, m_skill.FileExists() ?
            _L("Add the snapmaker-orca folder to your client's skills directory or share its SKILL.md path with the agent.") :
            _L("The bundled snapmaker-orca skill is missing."));
        hint->Wrap(FromDIP(550));
        body->Add(hint, 0, wxEXPAND | wxBOTTOM, gap);
        row = new wxBoxSizer(wxHORIZONTAL);
        auto* open = new wxButton(this, wxID_ANY, _L("Open skill folder"));
        auto* path = new wxButton(this, wxID_ANY, _L("Copy skill path"));
        open->Enable(m_skill.FileExists());
        path->Enable(m_skill.FileExists());
        row->Add(open, 0, wxRIGHT, gap);
        row->Add(path);
        body->Add(row, 0, wxBOTTOM, 2 * gap);
        m_status = new wxStaticText(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
        m_status->SetMinSize(FromDIP(wxSize(550, 48)));
        body->Add(m_status, 0, wxEXPAND);
        body->Add(new wxButton(this, wxID_CANCEL, _L("Close")), 0, wxALIGN_RIGHT);
        auto* outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(body, 1, wxEXPAND | wxALL, 2 * gap);
        SetSizerAndFit(outer);
        m_client->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
            m_permissions->SetValue(false);
            update();
        });
        m_transport->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { update(); });
        m_launch->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { update(); });
        m_permissions->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { update(); });
        m_copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { copy_config(); });
        m_install->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { install(); });
        open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (!wxLaunchDefaultApplication(m_skill.GetPath()))
                status(_L("Could not open the skill folder. Try Copy skill path."));
        });
        path->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            status(copy_text(m_skill.GetFullPath()) ? _L("Skill path copied.") : _L("Could not copy to the clipboard. Try again."));
        });
        update();
        wxGetApp().UpdateDlgDarkUI(this);
        CentreOnParent();
    }
};
} // namespace Slic3r::GUI::mcp_setup

namespace Slic3r::GUI {
inline int show_mcp_setup(wxWindow* parent, const std::string& http_token = {}, int port = 0)
{
    mcp_setup::Dialog dialog(parent, http_token, port);
    return dialog.ShowModal();
}
} // namespace Slic3r::GUI
#endif
