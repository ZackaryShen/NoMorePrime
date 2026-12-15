// Standalone Windows smoke test. No application, credentials, profiles or provider calls.
// From the repo root, in a Visual Studio x64 Developer PowerShell:
// cl /nologo /std:c++17 /EHsc /permissive- /W4 /WX /utf-8 /O2 /I src scripts/ai_assistant/mcp/test_pipe.cpp /Fe:pipe_test.exe
// .\pipe_test.exe
// All valid instances have a per-process suffix. The default endpoint is never opened.
#include "slic3r/Utils/AIMcpPipe.hpp"
#include <aclapi.h>
#include <cstdio>
#include <cstdlib>

using Slic3r::AIPrintAssistant::McpPipe;
#define CHECK(test)                                                                                  \
    do {                                                                                             \
        if (!(test)) {                                                                               \
            std::fprintf(stderr, "Check failed at %d, Windows error %lu\n", __LINE__, GetLastError()); \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (false)

namespace {
constexpr size_t MIB = 1024 * 1024;
const std::string instance = "Local_Smoke-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64());
const std::wstring name = LR"(\\.\pipe\Snapmaker.Orca.AI.MCP.v1.)" + std::wstring(instance.begin(), instance.end());

HANDLE client()
{
    return CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                       SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
}

struct Session
{
    McpPipe server;
    HANDLE peer = INVALID_HANDLE_VALUE;
    explicit Session(bool early = false)
    {
        CHECK(server.start(instance));
        CHECK(server.active() && !server.connected());
        if (!early)
            server.poll();
        CHECK(server.active() && !server.connected());
        peer = client();
        CHECK(peer != INVALID_HANDLE_VALUE);
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        CHECK(SetNamedPipeHandleState(peer, &mode, nullptr, nullptr));
        for (int i = 0; i != 5; ++i)
            server.poll();
        CHECK(server.connected() && !server.take());
    }
    void close()
    {
        if (peer != INVALID_HANDLE_VALUE)
            CloseHandle(std::exchange(peer, INVALID_HANDLE_VALUE));
    }
    ~Session() { close(); }

    void push(const std::string& data)
    {
        size_t pos = 0;
        const auto limit = GetTickCount64() + 3000;
        while (pos < data.size()) {
            CHECK(GetTickCount64() < limit);
            const auto part = static_cast<DWORD>((std::min)(size_t(32768), data.size() - pos));
            DWORD n = 0;
            CHECK(WriteFile(peer, data.data() + pos, part, &n, nullptr));
            pos += n;
            server.poll();
        }
    }

    std::string receive(size_t expected)
    {
        std::string result;
        result.reserve(expected);
        char buffer[8192];
        const auto limit = GetTickCount64() + 5000;
        while (result.size() < expected) {
            CHECK(GetTickCount64() < limit && server.connected());
            server.poll();
            DWORD n = 0;
            if (ReadFile(peer, buffer, sizeof(buffer), &n, nullptr))
                result.append(buffer, n);
            else
                CHECK(GetLastError() == ERROR_NO_DATA);
        }
        return result;
    }
};

void inspect_acl(HANDLE peer)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PACL acl = nullptr;
    const auto result = GetSecurityInfo(peer, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr, &descriptor);
    CHECK(result == ERROR_SUCCESS);
    CHECK(acl && acl->AceCount == 1);
    void* raw = nullptr;
    CHECK(GetAce(acl, 0, &raw));
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    CHECK(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && !(ace->Header.AceFlags & INHERITED_ACE));
    HANDLE token;
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD length = 0;
    CHECK(GetTokenInformation(token, TokenUser, user, sizeof(user), &length));
    CHECK(EqualSid(&ace->SidStart, reinterpret_cast<TOKEN_USER*>(user)->User.Sid));
    CloseHandle(token);
    LocalFree(descriptor);
}
} // namespace

int main()
{
    McpPipe other;
    for (const auto& bad : {"a\\b", "abc.txt", "../", "a:b", "a b", "a/b", "a\nb", "*"})
        CHECK(!other.start(bad) && !other.active());
    CHECK(!other.start(std::string(49, 'a')));
    auto longest = instance;
    longest.resize(48, '_');
    CHECK(other.start(longest));
    other.stop();
    {
        CHECK(other.start(instance));
        HANDLE early = client();
        CHECK(early != INVALID_HANDLE_VALUE);
        CloseHandle(early);
        other.poll();
        CHECK(!other.active() && client() == INVALID_HANDLE_VALUE);
    }
    {
        Session s;
        DWORD written = 0;
        CHECK(WriteFile(s.peer, "skip\n", 5, &written, nullptr) && written == 5);
        s.close();
        s.server.poll();
        CHECK(!s.server.active() && !s.server.take());
    }
    {
        Session s;
        s.push("partial");
        s.close();
        s.server.poll();
        CHECK(!s.server.active() && !s.server.take());
    }
    {
        Session s(true);
        inspect_acl(s.peer);
        CHECK(!other.start(instance));
        CHECK(client() == INVALID_HANDLE_VALUE);
        s.push("h\xc3");
        CHECK(!s.server.take());
        s.push("\xa9\n{\"cancel\":\"ab-12\"}\n");
        CHECK(s.server.take() == std::string("h\xc3\xa9"));
        CHECK(s.server.take() == std::string("{\"cancel\":\"ab-12\"}"));
        CHECK(!s.server.take());
        CHECK(s.server.send("cancelled"));
        DWORD available = 0;
        CHECK(PeekNamedPipe(s.peer, nullptr, 0, nullptr, &available, nullptr) && available == 10);
        CHECK(s.receive(10) == "cancelled\n");
        s.push("{\"cancel\":\"ab-12\"}\nrequest\n");
        CHECK(s.server.take() == std::string("request"));
        CHECK(s.server.send("ok") && s.receive(3) == "ok\n");
        s.close();
        for (int i = 0; i != 5; ++i)
            s.server.poll();
        CHECK(!s.server.active() && !s.server.connected() && !s.server.take());
        CHECK(client() == INVALID_HANDLE_VALUE);
    }
    {
        Session s;
        const std::string request(MIB, 'i');
        s.push(request + '\n');
        CHECK(s.server.take() == request);
        const std::string response(8 * MIB, 'o');
        CHECK(s.server.send(response));
        for (int i = 0; i != 100; ++i)
            s.server.poll();
        CHECK(s.server.active() && s.receive(response.size() + 1) == response + '\n');
        s.push("ok\n");
        CHECK(s.server.take().has_value());
        CHECK(s.server.send(response));
        s.server.poll();
        const auto before = GetTickCount64();
        s.server.stop();
        CHECK(GetTickCount64() - before < 1000 && !s.server.active());
    }
    for (const std::string bad : {"first\nsecond\n", "a\n{\"cancel\":\"1\"}\n{\"cancel\":\"1\"}\n", "\n", "\xc0\x80\n", "a\rb\n"}) {
        Session s;
        s.push(bad);
        CHECK(!s.server.active() && !s.server.take());
    }
    {
        Session s;
        s.push(std::string(MIB + 1, 'a'));
        CHECK(!s.server.active());
    }
    for (auto bad : {std::string("a\nb"), std::string("a\0b", 3), std::string("\xc0\x80"), std::string(8 * MIB + 1, 'b')}) {
        Session s;
        s.push("go\n");
        CHECK(s.server.take().has_value());
        CHECK(!s.server.send(std::move(bad)) && !s.server.active());
    }
    {
        Session s;
        s.push("go\n");
        CHECK(s.server.take().has_value());
        CHECK(s.server.send(std::string(8 * MIB, 'b')));
        s.server.poll();
        s.close();
        s.server.poll();
        CHECK(!s.server.active());
    }
    std::puts("Pipe limits, framing, UTF-8, cancellation, ACL, exclusivity, reconnect and stalled I/O passed.");
}
