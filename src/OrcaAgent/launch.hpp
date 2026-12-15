#pragma once
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <string>
#include <vector>

// The optional launcher only opens the sibling editor. The panel still asks the
// user before it opens a pipe. Never start another copy to bypass a disabled one.
inline bool orca_launch_if_needed(const std::wstring& pipe)
{
    if (pipe != LR"(\\.\pipe\Snapmaker.Orca.AI.MCP.v1)")
        return false;
    // Only --stdio --launch uses this callback. Do not consume a queued
    // cancellation: the input loop drains it before sending the first call.
    // For --call, in contrast, EOF is a valid end of the arguments object.
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const bool piped = GetFileType(input) == FILE_TYPE_PIPE;
    const auto client_open = [input, piped] {
        DWORD available = 0;
        return !piped || PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr) != FALSE;
    };
    if (!client_open())
        return false;
    auto ready = [&] { return WaitNamedPipeW(pipe.c_str(), 10) != FALSE; };
    if (ready())
        return true;
    if (GetLastError() != ERROR_FILE_NOT_FOUND)
        return false;
    wchar_t image[32768];
    const DWORD n = GetModuleFileNameW(nullptr, image, DWORD(std::size(image)));
    if (!n || n >= std::size(image))
        return false;
    const auto folder = std::wstring(image, n).substr(0, std::wstring(image, n).find_last_of(L'\\'));
    const auto exe = folder + L"\\snapmaker-orca.exe";

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool running = false;
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
        if (_wcsicmp(entry.szExeFile, L"snapmaker-orca.exe") == 0) {
            running = true;
            break;
        }
    CloseHandle(snapshot);
    if (running)
        return ready();

    // Only the child gets the request flag. A developer test script inherited
    // from a terminal must never run as part of an agent-initiated launch.
    std::vector<std::wstring> entries;
    wchar_t* env = GetEnvironmentStringsW();
    if (!env)
        return false;
    for (auto p = env; *p; p += wcslen(p) + 1) {
        const std::wstring key = std::wstring(p).substr(0, std::wstring(p).find(L'='));
        if (_wcsicmp(key.c_str(), L"SNAPMAKER_ORCA_AI_SCRIPT") && _wcsicmp(key.c_str(), L"SNAPMAKER_ORCA_MCP_LAUNCH") &&
            _wcsicmp(key.c_str(), L"SNAPMAKER_ORCA_MCP_TOKEN"))
            entries.emplace_back(p);
    }
    FreeEnvironmentStringsW(env);
    entries.emplace_back(L"SNAPMAKER_ORCA_MCP_LAUNCH=1");
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    std::wstring block;
    for (const auto& e : entries)
        block.append(e).push_back(0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + exe + L"\"";
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                        block.data(), folder.c_str(), &si, &process))
        return false;
    CloseHandle(process.hThread);
    // A late approval must not leave the editor accepting the next unrelated client.
    const std::wstring ticket = L"Local\\Snapmaker.Orca.Mcp.Launch." + std::to_wstring(process.dwProcessId);
    HANDLE pending = CreateEventW(nullptr, TRUE, TRUE, ticket.c_str());
    const auto deadline = GetTickCount64() + 55000;
    bool approved = false;
    while (pending && GetTickCount64() < deadline && client_open()) {
        if (ready()) {
            approved = client_open();
            break;
        }
        if (WaitForSingleObject(process.hProcess, 50) != WAIT_TIMEOUT)
            break;
    }
    if (pending)
        CloseHandle(pending);
    CloseHandle(process.hProcess);
    return approved;
}
#endif
