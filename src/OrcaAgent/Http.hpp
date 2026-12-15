#pragma once

#include "Protocol.hpp"
#include <charconv>
#include <map>

namespace orca_agent {
inline bool write_stdout(std::string_view text)
{
    while (!text.empty()) {
        DWORD n = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(),
                       static_cast<DWORD>(std::min<size_t>(text.size(), 32768)), &n, nullptr) || !n)
            return false;
        text.remove_prefix(n);
    }
    return true;
}

inline bool number(std::string_view value, unsigned& result)
{
    auto end = value.data() + value.size();
    auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc() && parsed.ptr == end;
}

inline std::string lower(std::string text)
{
    for (char& ch : text)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch + ('a' - 'A'));
    return text;
}

inline std::string trim(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t");
    if (first == value.npos)
        return {};
    return std::string(value.substr(first, value.find_last_not_of(" \t") - first + 1));
}

// The catalog only has ASCII names. Modern HTTP also permits the base64
// sentinel representation of the same name (MCP 2026-07-28).
inline bool matches_name(std::string_view header, const Json& value)
{
    if (!value.is_string())
        return false;
    const auto& text = value.get_ref<const std::string&>();
    if (header.substr(0, 9) != "=?base64?")
        return header == text;
    if (header.size() < 15 || header.substr(header.size() - 2) != "?=")
        return false;
    header = header.substr(9, header.size() - 11);
    if (!base64(header))
        return false;
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned buffer = 0, bits = 0;
    size_t i = 0;
    for (char c : header) {
        if (c == '=')
            break;
        buffer = (buffer << 6) | unsigned(alphabet.find(c));
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (i == text.size() || static_cast<unsigned char>(text[i++]) != ((buffer >> bits) & 255))
                return false;
        }
    }
    return i == text.size();
}

inline std::string http_token()
{
    char bytes[129]{};
    const DWORD n = GetEnvironmentVariableA("SNAPMAKER_ORCA_MCP_TOKEN", bytes, sizeof(bytes));
    if (!n && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return random_hex(32);
    if (n < 32 || n > 128 || !identifier(std::string_view(bytes, n)))
        throw std::runtime_error("Invalid token");
    SetEnvironmentVariableA("SNAPMAKER_ORCA_MCP_TOKEN", nullptr);
    return std::string(bytes, n);
}

inline bool authenticated(const std::string& header, const std::string& token)
{
    if (header.size() != token.size() + 7 || lower(header.substr(0, 7)) != "bearer ")
        return false;
    unsigned diff = 0;
    for (size_t i = 0; i < token.size(); ++i)
        diff |= unsigned(header[i + 7] ^ token[i]);
    return diff == 0;
}

// A bounded set of nonblocking, one-POST connections. There is deliberately
// no cross-client HTTP session, SSE subscription, proxying, CORS or replay.
// Legacy clients carry MCP-Protocol-Version after initialize. The modern
// transport mirrors the version, method and tool name in mandatory headers.
class HttpPeer : public std::enable_shared_from_this<HttpPeer>
{
    static constexpr size_t HeaderLimit = 16384;
    SOCKET socket;
    ULONGLONG deadline = GetTickCount64() + 10000;
    std::string input, output;
    std::map<std::string, std::string> headers;
    size_t offset = 0;
    unsigned length = 0;
    bool got_headers = false, waiting = false, modern = false;
    Json request_id;

    void respond(const std::string& status, const Json& msg = nullptr)
    {
        waiting = false;
        deadline = GetTickCount64() + 15000;
        std::string body = msg.is_null() ? "" : msg.dump();
        output = "HTTP/1.1 " + status + "\r\nConnection: close\r\nCache-Control: no-store\r\n";
        if (!body.empty())
            output += "Content-Type: application/json\r\n";
        if (status == "405 Method Not Allowed")
            output += "Allow: POST\r\n";
        if (status == "401 Unauthorized")
            output += "WWW-Authenticate: Bearer\r\n";
        output += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
        output += body;
    }

    void head(size_t end, const std::string& authority, const std::string& token)
    {
        const auto first = input.find("\r\n");
        const auto start = input.substr(0, first);
        for (size_t at = first + 2; at < end;) {
            const size_t next = input.find("\r\n", at);
            const auto line = std::string_view(input).substr(at, next - at);
            const auto sep = line.find(':');
            if (sep == line.npos || !identifier(line.substr(0, sep)) ||
                !std::all_of(line.begin(), line.end(), [](unsigned char ch) { return ch == '\t' || (ch >= 32 && ch <= 126); }))
                return respond("400 Bad Request");
            const auto key = lower(std::string(line.substr(0, sep)));
            if (!headers.emplace(key, trim(line.substr(sep + 1))).second || headers.size() > 80)
                return respond("400 Bad Request");
            at = next + 2;
        }
        const auto host = lower(headers["host"]);
        if (host != authority && host != "localhost" + authority.substr(authority.find(':')))
            return respond("403 Forbidden");
        if (headers.count("origin") && lower(headers["origin"]) != "http://" + host)
            return respond("403 Forbidden");
        if (!authenticated(headers["authorization"], token))
            return respond("401 Unauthorized");
        headers.erase("authorization");
        if (start != "POST /mcp HTTP/1.1") {
            if (start == "GET /mcp HTTP/1.1" || start == "DELETE /mcp HTTP/1.1" || start == "OPTIONS /mcp HTTP/1.1")
                return respond("405 Method Not Allowed");
            return respond("404 Not Found");
        }
        // Exactly one Content-Length, no ambiguous framing or pipelining.
        if (headers.count("transfer-encoding") || headers.count("content-encoding") || headers.count("expect"))
            return respond("400 Bad Request");
        if (!headers.count("content-length"))
            return respond("411 Length Required");
        if (!number(headers.at("content-length"), length))
            return respond("400 Bad Request");
        if (length > ClientLimit)
            return respond("413 Payload Too Large");
        auto type = lower(headers["content-type"]);
        if (trim(type.substr(0, type.find(';'))) != "application/json")
            return respond("415 Unsupported Media Type");
        got_headers = true;
        input.erase(0, end + 4);
    }

    void dispatch(Protocol& protocol)
    {
        Json msg;
        try {
            msg = parse(input);
        } catch (...) {
            return respond("400 Bad Request", rpc_error(nullptr, -32700, "Parse error"));
        }
        input.clear();
        const Json empty = Json::object();
        const Json& method = msg.contains("method") ? msg.at("method") : empty;
        const Json& params = msg.contains("params") ? msg.at("params") : empty;
        const Json& meta = params.contains("_meta") ? params.at("_meta") : empty;
        if (msg.contains("id") && valid_id(msg.at("id")))
            request_id = msg.at("id");
        const bool versioned = headers.count("mcp-protocol-version") != 0;
        const auto& version = headers["mcp-protocol-version"];
        modern = meta.contains(VersionKey) || version == Current || method == "server/discover";
        // Legacy mirror headers are optional. If supplied they must match
        // too, including on cancellation notifications.
        const bool required = modern && msg.contains("id");
        const bool named = method == "tools/call" || method == "prompts/get" || method == "resources/read";
        const char* field = method == "resources/read" ? "uri" : "name";
        if ((required && (!versioned || !meta.contains(VersionKey) || !headers.count("mcp-method"))) ||
            (meta.contains(VersionKey) && meta.at(VersionKey) != version) ||
            (method == "initialize" && versioned && params.contains("protocolVersion") && params.at("protocolVersion") != version) ||
            (headers.count("mcp-method") && method != headers.at("mcp-method")) ||
            (required && named && !headers.count("mcp-name")) ||
            (headers.count("mcp-name") && (!named || !params.contains(field) || !matches_name(headers.at("mcp-name"), params.at(field)))))
            return respond("400 Bad Request", rpc_error(request_id, -32020, "Header mismatch"));
        if (versioned && version != Current && !legacy_version(version))
            return respond("400 Bad Request", bad_version(request_id, version));
        std::string legacy;
        if (!modern && method != "initialize")
            legacy = versioned ? version : March;
        // The March 2025 HTTP binding allowed batches. Modern metadata in a
        // legacy envelope must not bypass the per-request mirror checks.
        if (msg.is_array() && (legacy != March || std::any_of(msg.begin(), msg.end(), [](const Json& item) {
                if (!item.contains("params"))
                    return false;
                const auto& p = item.at("params");
                return p.contains("_meta") && p.at("_meta").contains(VersionKey);
            })))
            return respond("400 Bad Request", rpc_error(nullptr, -32600, "Expected one HTTP message"));
        waiting = true;
        protocol.dispatch(msg, legacy, [weak = weak_from_this()](Json result) {
            if (auto client = weak.lock()) {
                const int code = result.contains("error") ? result.at("error").value("code", 0) : 0;
                client->respond(result.is_null() ? "202 Accepted" :
                                client->modern && code == -32601 ? "404 Not Found" :
                                code == -32022 || code == -32600 ? "400 Bad Request" : "200 OK", result);
            }
        });
    }

public:
    explicit HttpPeer(SOCKET s) : socket(s) {}
    HttpPeer(const HttpPeer&) = delete;
    HttpPeer& operator=(const HttpPeer&) = delete;
    ~HttpPeer() { closesocket(socket); }

    bool poll(Protocol& protocol, OrcaPipe& pipe, const std::string& host, const std::string& token)
    {
        if (waiting) {
            char byte;
            const int n = recv(socket, &byte, 1, MSG_PEEK);
            if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
                return true;
            // Modern clients abandon a request by closing the response stream.
            // Legacy HTTP disconnection alone is not a cancellation.
            if (modern)
                pipe.cancel(request_id);
            return false;
        }
        if (GetTickCount64() >= deadline)
            return false;
        if (output.empty()) {
            std::array<char, 32768> buf;
            for (int i = 0; i < 8; ++i) {
                const int n = recv(socket, buf.data(), int(buf.size()), 0);
                if (n == SOCKET_ERROR)
                    return WSAGetLastError() == WSAEWOULDBLOCK;
                if (!n)
                    return false;
                input.append(buf.data(), static_cast<size_t>(n));
                if (!got_headers) {
                    const auto end = input.find("\r\n\r\n");
                    if ((end == input.npos ? input.size() : end + 4) > HeaderLimit) {
                        respond("431 Request Header Fields Too Large");
                        break;
                    }
                    if (end == input.npos)
                        continue;
                    head(end, host, token);
                    if (!output.empty())
                        break;
                }
                if (input.size() < length)
                    continue;
                if (input.size() > length)
                    respond("400 Bad Request");
                else
                    dispatch(protocol);
                break;
            }
        }
        if (output.empty())
            return true;
        const int n = send(socket, output.data() + offset, int(output.size() - offset), 0);
        if (n == SOCKET_ERROR)
            return WSAGetLastError() == WSAEWOULDBLOCK;
        offset += static_cast<size_t>(n);
        return offset < output.size();
    }
};

inline bool nonblocking(SOCKET socket)
{
    u_long flag = 1;
    return ioctlsocket(socket, FIONBIO, &flag) == 0;
}

inline int run_http(Protocol& protocol, OrcaPipe& pipe, unsigned port, DWORD parent_pid)
{
    // The startup record contains a bearer secret. Never send it to a terminal,
    // a regular file, a log, command-line arguments or a request URL.
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_PIPE)
        throw std::runtime_error("HTTP requires redirected stdout");
    const auto token = http_token();
    HANDLE parent = parent_pid ? OpenProcess(SYNCHRONIZE, FALSE, parent_pid) : nullptr;
    if (parent_pid && (!parent || WaitForSingleObject(parent, 0) != WAIT_TIMEOUT))
        throw std::runtime_error("Missing parent");
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        throw std::runtime_error("Winsock unavailable");
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(static_cast<u_short>(port));
    int len = sizeof(local);
    BOOL exclusive = TRUE;
    if (listener == INVALID_SOCKET ||
        setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) || listen(listener, 8) || !nonblocking(listener) ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len))
        throw std::runtime_error("Listener unavailable");

    const std::string host = "127.0.0.1:" + std::to_string(ntohs(local.sin_port));
    if (!write_stdout(Json{{"url", "http://" + host + "/mcp"}, {"token", token}}.dump() + "\n"))
        throw std::runtime_error("Missing status pipe");

    std::vector<std::shared_ptr<HttpPeer>> clients;
    while (!parent || WaitForSingleObject(parent, 0) == WAIT_TIMEOUT) {
        if (clients.size() < 8) {
            SOCKET s = accept(listener, nullptr, nullptr);
            if (s != INVALID_SOCKET) {
                if (nonblocking(s))
                    clients.push_back(std::make_shared<HttpPeer>(s));
                else
                    closesocket(s);
            } else if (WSAGetLastError() != WSAEWOULDBLOCK)
                break;
        }
        for (auto it = clients.begin(); it != clients.end();) {
            if ((*it)->poll(protocol, pipe, host, token))
                ++it;
            else
                it = clients.erase(it);
        }
        pipe.pump();
        Sleep(clients.empty() && !pipe.pending() ? 30 : 5);
    }
    pipe.shutdown();
    clients.clear();
    closesocket(listener);
    WSACleanup();
    if (parent)
        CloseHandle(parent);
    return 0;
}
} // namespace orca_agent
