#pragma once

// The adapter never starts Orca or reads a project. Only a user-enabled app
// instance can service these requests. All I/O and callbacks run on one thread.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")

namespace orca_agent {
using Json = nlohmann::json;
using Reply = std::function<void(Json)>;
constexpr size_t MiB = 1024 * 1024;
constexpr size_t ClientLimit = MiB + 65536;
constexpr size_t OutputLimit = 17 * MiB;
constexpr char Offline[] = "Open AI Assistant in Snapmaker Orca, open Assistant settings and select Enable MCP. "
                           "Check that the selected instance is running.";
constexpr char Interrupted[] = "Lost the Orca connection. The operation may have taken effect. "
                               "Check the project before repeating an edit.";

inline std::string random_hex(size_t bytes)
{
    std::array<unsigned char, 32> data{};
    if (bytes > data.size() ||
        BCryptGenRandom(nullptr, data.data(), static_cast<ULONG>(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("Randomness unavailable");
    std::string output;
    constexpr char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < bytes; ++i) {
        output += digits[data[i] >> 4];
        output += digits[data[i] & 15];
    }
    return output;
}

inline bool identifier(std::string_view s, bool dots = false)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [dots](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_' || (dots && c == '.');
    });
}

inline Json parse(std::string_view text)
{
    // Reject invalid UTF-8, numeric overflow, ambiguous duplicate keys and
    // extreme nesting. Never include a parser diagnostic in a protocol reply.
    if (text.find('\0') != text.npos)
        throw std::runtime_error("Invalid JSON");
    std::vector<std::set<std::string>> keys;
    return Json::parse(text.begin(), text.end(), [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 128)
            throw std::runtime_error("JSON nesting limit exceeded");
        if (event == Json::parse_event_t::object_start)
            keys.emplace_back();
        else if (event == Json::parse_event_t::object_end)
            keys.pop_back();
        else if (event == Json::parse_event_t::key && !keys.back().insert(value.get<std::string>()).second)
            throw std::runtime_error("Duplicate key");
        return true;
    });
}

inline bool valid_depth(const Json& value, unsigned remaining)
{
    if (!value.is_structured())
        return true;
    for (const auto& child : value)
        if (!remaining || !valid_depth(child, remaining - 1))
            return false;
    return true;
}

inline bool base64(std::string_view data)
{
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (data.empty() || data.size() % 4)
        return false;
    size_t i = 0;
    while (i < data.size() && alphabet.find(data[i]) != alphabet.npos)
        ++i;
    if (i == data.size())
        return true;
    if (i == 0)
        return false;
    const auto last = alphabet.find(data[i - 1]);
    return (data.substr(i) == "=" && !(last & 3)) || (data.substr(i) == "==" && !(last & 15));
}

inline Json tool_error(const char* message)
{
    return {{"isError", true}, {"content", Json::array({{{"type", "text"}, {"text", Json{{"message", message}}.dump()}}})}};
}

inline Json tool_result(Json wire, const std::string& id)
{
    if (!wire.is_object() || wire.at("id") != id || !wire.at("failed").is_boolean() ||
        (wire.contains("images") && !wire.at("images").is_array()))
        throw std::runtime_error("Invalid native response");
    Json content = Json::array({{{"type", "text"}, {"text", wire.at("result").dump()}}});
    if (wire.contains("images")) {
        for (auto& image : wire.at("images")) {
            const auto& mime = image.at("mimeType");
            auto& data = image.at("data");
            if ((mime != "image/png" && mime != "image/jpeg" && mime != "image/webp" && mime != "image/gif") ||
                !base64(data.get_ref<const std::string&>()))
                throw std::runtime_error("Invalid native image");
            content.push_back({{"type", "image"}, {"mimeType", mime}, {"data", std::move(data)}});
        }
    }
    return {{"content", std::move(content)}, {"isError", wire.at("failed")}};
}

class OrcaPipe
{
    struct Operation {
        Json client_id;
        std::string wire_id, output, input;
        Reply reply;
        ULONGLONG deadline;
        size_t sent = 0;
        bool cancelled = false;
        std::optional<bool> launch_ready;
    };

    std::wstring name = LR"(\\.\pipe\Snapmaker.Orca.AI.MCP.v1)";
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::optional<Operation> current;
    using Launcher = bool (*)(const std::wstring&);
    Launcher launch = nullptr;

    void close_pipe()
    {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
    }

    bool connect()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            // The user may disable and re-enable MCP while the agent is idle.
            // No call has started yet, so dropping a dead handle cannot replay
            // an operation. Unsolicited bytes also invalidate an idle session.
            DWORD ready = 0;
            if (PeekNamedPipe(handle, nullptr, 0, nullptr, &ready, nullptr) && ready == 0)
                return true;
            close_pipe();
        }
        handle = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        if (handle != INVALID_HANDLE_VALUE && SetNamedPipeHandleState(handle, &mode, nullptr, nullptr))
            return true;
        close_pipe();
        return false;
    }

    void finish(Json result)
    {
        auto done = std::move(current->reply);
        current.reset();
        if (done)
            done(std::move(result));
    }

    void lost()
    {
        close_pipe();
        if (current)
            finish(tool_error(current->sent ? Interrupted : Offline));
    }

public:
    explicit OrcaPipe(const std::string& instance, Launcher first = nullptr) : launch(first)
    {
        if (!instance.empty()) {
            if (instance.size() > 48 || !identifier(instance))
                throw std::runtime_error("Invalid instance");
            name += L'.';
            name.append(instance.begin(), instance.end());
        }
    }
    OrcaPipe(const OrcaPipe&) = delete;
    OrcaPipe& operator=(const OrcaPipe&) = delete;
    ~OrcaPipe() { close_pipe(); }

    bool pending() const { return current.has_value(); }
    bool matches(const Json& id) const { return current && current->client_id == id; }

    void call(const Json& client_id, const std::string& tool, const Json& args, Reply reply)
    {
        if (current)
            return reply(tool_error("Orca is busy with another request. Wait for it to finish."));
        // Keep the 36-byte wire ID width stable for the native byte limit.
        const std::string id = random_hex(16) + "-mcp";
        std::string line = Json{{"id", id}, {"name", tool}, {"arguments", args}}.dump();
        if (line.size() > MiB)
            return reply(tool_error("The Orca request exceeds 1 MiB. Reduce the input size."));
        line += '\n';
        current.emplace(Operation{client_id, id, std::move(line), {}, std::move(reply), GetTickCount64() + 300000, 0, false, {}});
        if (auto first = std::exchange(launch, nullptr)) {
            // Waiting for the editor and its opt-in prompt can take seconds.
            // Let stdio drain queued notifications and detect a disconnected
            // client before opening a session or submitting this first edit.
            current->launch_ready = first(name);
            return;
        }
        if (!connect())
            return lost();
        pump();
    }

    // A client cancellation has no JSON-RPC response. Retain the operation
    // until acknowledged, so a late reply cannot be consumed by the next call.
    void cancel(const Json& id, bool timeout = false)
    {
        if (!matches(id) || current->cancelled)
            return;
        current->cancelled = true;
        auto done = std::exchange(current->reply, Reply{});
        current->deadline = GetTickCount64() + 2000;
        if (current->sent)
            current->output += Json{{"cancel", current->wire_id}}.dump() + "\n";
        else
            current.reset();
        if (done)
            done(timeout ? tool_error("Orca timed out. Check the project before repeating an edit.") : Json(nullptr));
    }

    void shutdown()
    {
        if (current) {
            current->reply = {};
            cancel(current->client_id);
            const auto deadline = GetTickCount64() + 350;
            while (current && current->sent < current->output.size() && GetTickCount64() < deadline) {
                pump();
                Sleep(2);
            }
        }
        close_pipe();
        current.reset();
    }

    // Match the native peer's nonblocking byte-mode framing and bounded work
    // per poll. A broken transport is never replayed, even for read-only tools.
    void pump(bool input_drained = true)
    {
        if (!current)
            return;
        if (GetTickCount64() >= current->deadline) {
            if (current->cancelled)
                return lost();
            cancel(current->client_id, true);
            if (!current)
                return;
        }
        auto& op = *current;
        if (op.launch_ready.has_value()) {
            if (!input_drained)
                return;
            if (!*op.launch_ready || !connect())
                return lost();
            op.launch_ready.reset();
        }
        for (int i = 0; i < 16 && op.sent < op.output.size(); ++i) {
            DWORD written = 0;
            const auto count = static_cast<DWORD>(std::min<size_t>(32768, op.output.size() - op.sent));
            if (!WriteFile(handle, op.output.data() + op.sent, count, &written, nullptr))
                return lost();
            if (!written)
                break;
            op.sent += written;
        }
        std::array<char, 32768> buf;
        for (int i = 0; i < 16; ++i) {
            DWORD count = 0;
            if (!ReadFile(handle, buf.data(), DWORD(buf.size()), &count, nullptr)) {
                if (GetLastError() == ERROR_NO_DATA)
                    return;
                return lost();
            }
            if (!count)
                return lost();
            const auto end = buf.begin() + count;
            const auto eol = std::find(buf.begin(), end, '\n');
            if (op.input.size() + (eol - buf.begin()) > 8 * MiB)
                return lost();
            op.input.append(buf.data(), static_cast<size_t>(eol - buf.begin()));
            if (eol == end)
                continue;
            if (eol + 1 != end || (!op.cancelled && op.sent != op.output.size()))
                return lost();
            Json result;
            try {
                result = tool_result(parse(op.input), op.wire_id);
            } catch (...) {
                return lost();
            }
            // A cancellation can race a response. If only part of its line
            // was sent, discard this connection rather than splice frames.
            if (op.sent != op.output.size())
                close_pipe();
            return finish(std::move(result));
        }
    }
};
} // namespace orca_agent
