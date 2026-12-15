#pragma once

#ifdef _WIN32

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <windows.h>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

namespace Slic3r::AIPrintAssistant {

// Owned and pumped on one thread. PIPE_NOWAIT byte mode permits short writes
// and keeps no outstanding I/O or callbacks alive across stop() or destruction.
class McpPipe
{
public:
    McpPipe() = default;
    ~McpPipe() { stop(); }
    McpPipe(const McpPipe&) = delete;
    McpPipe& operator=(const McpPipe&) = delete;

    bool start(const std::string& instance = {})
    {
        if (active() || instance.size() > 48 || !std::all_of(instance.begin(), instance.end(), identifier))
            return false;

        std::wstring name = LR"(\\.\pipe\Snapmaker.Orca.AI.MCP.v1)";
        if (!instance.empty()) {
            name += L'.';
            name.append(instance.begin(), instance.end());
        }

        // Do not fall back to the default DACL, which can include Everyone.
        // The client opens a duplex pipe with GENERIC_READ | GENERIC_WRITE.
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return false;
        alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
        DWORD length = 0;
        const BOOL found = GetTokenInformation(token, TokenUser, user, sizeof(user), &length);
        CloseHandle(token);
        if (!found)
            return false;

        PSID sid = reinterpret_cast<TOKEN_USER*>(user)->User.Sid;
        alignas(DWORD) BYTE storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
        auto* acl = reinterpret_cast<ACL*>(storage);
        SECURITY_DESCRIPTOR descriptor{};
        if (!IsValidSid(sid) || !InitializeAcl(acl, sizeof(storage), ACL_REVISION) ||
            !AddAccessAllowedAce(acl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE, sid) ||
            !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) ||
            !SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
            return false;
        SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
        m_pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                  1, BUFFER_SIZE, BUFFER_SIZE, 0, &security);
        return active();
    }

    void stop() noexcept
    {
        if (active()) {
            // Never flush here. A stalled client must not hold up the UI.
            DisconnectNamedPipe(m_pipe);
            CloseHandle(m_pipe);
            m_pipe = INVALID_HANDLE_VALUE;
        }
        m_connected = m_pending = m_saw_cancel = false;
        m_request.reset();
        m_cancel.reset();
        m_input.clear();
        m_output.clear();
        m_written = 0;
    }

    bool active() const noexcept { return m_pipe != INVALID_HANDLE_VALUE; }
    bool connected() const noexcept { return m_connected; }

    void poll()
    {
        if (!active())
            return;
        if (!m_connected) {
            // In PIPE_NOWAIT mode only ERROR_PIPE_CONNECTED proves a client
            // exists. Never listen again after this client's handle closes.
            if (ConnectNamedPipe(m_pipe, nullptr))
                return;
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_LISTENING)
                return;
            if (err != ERROR_PIPE_CONNECTED)
                return stop();
            m_connected = true;
        }

        // Limit work even if a writer continually refills the pipe.
        std::array<char, CHUNK> bytes;
        for (unsigned i = 0; i != CHUNKS_PER_POLL; ++i) {
            DWORD read = 0;
            if (!ReadFile(m_pipe, bytes.data(), CHUNK, &read, nullptr)) {
                if (GetLastError() != ERROR_NO_DATA)
                    return stop();
                break;
            }
            if (!read || !consume(bytes.data(), read))
                return stop();
        }
        write_pending();
    }

    std::optional<std::string> take()
    {
        if (m_request)
            return std::exchange(m_request, std::nullopt);
        return std::exchange(m_cancel, std::nullopt);
    }

    bool send(std::string line)
    {
        if (!connected() || !m_pending || m_request || !m_output.empty() || !valid(line, RESPONSE_LIMIT)) {
            stop();
            return false;
        }
        m_cancel.reset();
        line += '\n';
        m_output = std::move(line);
        // Small replies can reach the client immediately. poll() continues short writes.
        write_pending();
        return connected();
    }

    static constexpr size_t REQUEST_LIMIT  = 1024 * 1024;
    static constexpr size_t RESPONSE_LIMIT = 8 * REQUEST_LIMIT;

private:
    static constexpr DWORD BUFFER_SIZE = 256 * 1024;
    static constexpr DWORD CHUNK = 32 * 1024;
    static constexpr unsigned CHUNKS_PER_POLL = 16;

    void write_pending()
    {
        for (unsigned i = 0; i != CHUNKS_PER_POLL && !m_output.empty(); ++i) {
            const DWORD count = (std::min)(CHUNK, static_cast<DWORD>(m_output.size() - m_written));
            DWORD written = 0;
            if (!WriteFile(m_pipe, m_output.data() + m_written, count, &written, nullptr))
                return stop();
            if (!written)
                break;
            m_written += written;
            if (m_written == m_output.size()) {
                m_output.clear();
                m_written = 0;
                m_pending = false;
            }
        }
    }

    static bool identifier(char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    }

    static bool valid(const std::string& text, size_t limit)
    {
        return !text.empty() && text.size() <= limit && text.find_first_of("\r\n\0", 0, 3) == std::string::npos &&
               MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0;
    }

    // Only the adapter's small cancellation envelope may overtake a call.
    // The dispatcher verifies that the ID belongs to the active operation.
    static bool cancellation(const std::string& line)
    {
        constexpr char prefix[] = "{\"cancel\":\"";
        constexpr size_t first = sizeof(prefix) - 1;
        return line.size() > first + 2 && line.size() <= 128 && line.compare(0, first, prefix) == 0 &&
               line.compare(line.size() - 2, 2, "\"}") == 0 &&
               std::all_of(line.begin() + first, line.end() - 2, identifier);
    }

    bool consume(const char* bytes, DWORD count)
    {
        const char* end = bytes + count;
        while (bytes < end) {
            const char* newline = std::find(bytes, end, '\n');
            const size_t limit = m_pending ? 128 : REQUEST_LIMIT;
            if (m_input.size() + size_t(newline - bytes) > limit)
                return false;
            m_input.append(bytes, size_t(newline - bytes));
            if (newline == end)
                break;
            if (!valid(m_input, limit))
                return false;
            if (cancellation(m_input)) {
                // A late cancellation can race the completed response.
                if (m_pending && m_output.empty()) {
                    if (m_saw_cancel)
                        return false;
                    m_saw_cancel = true;
                    m_cancel.emplace(std::move(m_input));
                }
            } else {
                if (m_pending)
                    return false;
                m_pending = true;
                m_saw_cancel = false;
                m_request.emplace(std::move(m_input));
            }
            m_input.clear();
            bytes = newline + 1;
        }
        return true;
    }

    HANDLE m_pipe = INVALID_HANDLE_VALUE;
    bool m_connected = false;
    bool m_pending = false;
    bool m_saw_cancel = false;
    std::optional<std::string> m_request;
    std::optional<std::string> m_cancel;
    std::string m_input;
    std::string m_output;
    size_t m_written = 0;
};

} // namespace Slic3r::AIPrintAssistant

#endif // _WIN32
