#pragma once
#ifdef _WIN32
#include "AIPrintAssistantCredentials.hpp"
#include <wx/stdpaths.h>
#include <wx/filename.h>
#include <openssl/rand.h>
#include <windows.h>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AIPrintAssistant {

// Own just the adapter started by this panel. Its pipe suffix is random and
// independent of the bearer token. Existing stdio adapters use the default pipe.
class McpHttp
{
public:
    McpHttp()                          = default;
    McpHttp(const McpHttp&)            = delete;
    McpHttp& operator=(const McpHttp&) = delete;
    ~McpHttp() { stop(); }

    static constexpr const char* credential   = "local_mcp_http";
    static constexpr int         default_port = 13639;
    int                          port() const { return m_port; }
    const std::string&           token() const { return m_token; }
    bool                         starting() const { return m_output.h != nullptr; }
    bool                         running() const { return m_process != nullptr; }

    void stop()
    {
        if (m_process) {
            if (WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
                TerminateProcess(m_process, 0);
            CloseHandle(m_process);
            m_process = nullptr;
        }
        m_output.reset();
        m_token.clear();
    }

    bool start(const std::string& instance, const std::string& profile, int port = default_port)
    {
        if (port < 1024 || port > 65535)
            return false;
        if (running() || instance.empty() || instance.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
            return false;
        const wxFileName file(wxFileName(wxStandardPaths::Get().GetExecutablePath()).GetPath(), "snapmaker-orca-mcp.exe");
        if (!file.FileExists())
            return false;
        auto secret = find_api_key(credential, profile).value_or("");
        if (secret.empty()) {
            unsigned char random[32];
            if (RAND_bytes(random, sizeof random) != 1)
                return false;
            const char* hex = "0123456789abcdef";
            for (unsigned char c : random) {
                secret += hex[c >> 4];
                secret += hex[c & 15];
            }
            save_api_key(credential, profile, secret);
        }
        if (secret.size() != 64 || secret.find_first_not_of("0123456789abcdef") != std::string::npos)
            return false;
        // Do not put credentials in the command line, logs or parent environment.
        std::wstring env = L"SNAPMAKER_ORCA_MCP_TOKEN=";
        env.append(secret.begin(), secret.end()).push_back(0);
        wchar_t    sys[MAX_PATH];
        const auto size = GetWindowsDirectoryW(sys, MAX_PATH);
        if (!size || size >= MAX_PATH)
            return false;
        env.append(L"SystemRoot=").append(sys).push_back(0);
        const auto   exe = file.GetFullPath().ToStdWstring();
        std::wstring cmd = L"\"" + exe + L"\" --http --port " + std::to_wstring(port) + L" --parent-pid " +
                           std::to_wstring(GetCurrentProcessId()) + L" --instance " + std::wstring(instance.begin(), instance.end());
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        PipeHandle          reader, writer, devnull;
        if (!CreatePipe(&reader.h, &writer.h, &sa, 4096) || !SetHandleInformation(reader.h, HANDLE_FLAG_INHERIT, 0))
            return false;
        devnull.h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        if (devnull.h == INVALID_HANDLE_VALUE)
            return false;
        STARTUPINFOEXW si{};
        si.StartupInfo.cb         = sizeof(si);
        si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdOutput = writer.h;
        si.StartupInfo.hStdInput = si.StartupInfo.hStdError = devnull.h;
        SIZE_T bytes                                        = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        std::vector<unsigned char> storage(bytes);
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes))
            return false;
        HANDLE              allowed[]{writer.h, devnull.h};
        PROCESS_INFORMATION pi{};
        const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, allowed, sizeof allowed,
                                                  nullptr, nullptr) &&
                        CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, env.data(),
                                       file.GetPath().wc_str(), &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok)
            return false;
        CloseHandle(pi.hThread);
        m_process  = pi.hProcess;
        m_output.h = std::exchange(reader.h, nullptr);
        m_port     = port;
        m_started  = GetTickCount64();
        m_token    = std::move(secret);
        return true;
    }

    // Pumped by the same timer as the MCP pipe, without waiting on the UI thread.
    bool poll()
    {
        if (!running())
            return true;
        if (WaitForSingleObject(m_process, 0) != WAIT_TIMEOUT)
            return false;
        if (!m_output.h)
            return true;
        char  line[1024];
        DWORD n = 0;
        if (!PeekNamedPipe(m_output.h, line, sizeof line, &n, nullptr, nullptr) || n >= sizeof line)
            return false;
        if (std::find(line, line + n, '\n') == line + n)
            return GetTickCount64() - m_started < 10000;
        const auto msg = nlohmann::json::parse(line, line + n, nullptr, false);
        m_output.reset();
        const auto address = "http://127.0.0.1:" + std::to_string(m_port) + "/mcp";
        return msg.is_object() && msg.value("url", "") == address && msg.value("token", "") == m_token;
    }

private:
    struct PipeHandle
    {
        HANDLE h = nullptr;
        void   reset()
        {
            if (h && h != INVALID_HANDLE_VALUE)
                CloseHandle(h);
            h = nullptr;
        }
        ~PipeHandle() { reset(); }
    } m_output;
    int         m_port    = default_port;
    HANDLE      m_process = nullptr;
    ULONGLONG   m_started = 0;
    std::string m_token;
};
} // namespace Slic3r::AIPrintAssistant
#endif
