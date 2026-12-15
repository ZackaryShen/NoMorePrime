// Standalone Windows MCP adapter. Build main.cpp as a console executable with
// /std:c++17 /EHsc /utf-8 and nlohmann/json.hpp. tools.json lives beside it.
#include "Http.hpp"
#include "launch.hpp"
#include <cstdio>

namespace orca_agent {
enum class Mode { Stdio, Http, List, Describe, Call, Help };

struct Options {
    Mode mode = Mode::Stdio;
    std::string instance, tool;
    unsigned port = 0, parent = 0;
    bool launch = false;
};

Options options(int argc, wchar_t** argv)
{
    Options result;
    bool selected = false, has_port = false;
    auto invalid = [] { throw std::runtime_error("Invalid arguments"); };
    auto select_mode = [&](Mode mode) {
        if (selected)
            invalid();
        selected = true;
        result.mode = mode;
    };
    for (int i = 1; i < argc; ++i) {
        std::wstring_view arg = argv[i];
        auto next = [&] {
            if (++i >= argc)
                invalid();
            std::string value;
            for (wchar_t c : std::wstring_view(argv[i])) {
                if (c > 127)
                    invalid();
                value += static_cast<char>(c);
            }
            return value;
        };
        if (arg == L"--stdio")
            select_mode(Mode::Stdio);
        else if (arg == L"--http")
            select_mode(Mode::Http);
        else if (arg == L"--list-tools")
            select_mode(Mode::List);
        else if (arg == L"--describe" || arg == L"--call") {
            select_mode(arg == L"--describe" ? Mode::Describe : Mode::Call);
            result.tool = next();
            if (!identifier(result.tool, true) || result.tool.size() > 128)
                invalid();
        } else if (arg == L"--help" || arg == L"-h")
            select_mode(Mode::Help);
        else if (arg == L"--instance" && result.instance.empty()) {
            result.instance = next();
            if (!identifier(result.instance) || result.instance.size() > 48)
                invalid();
        } else if (arg == L"--launch" && !result.launch)
            result.launch = true;
        else if (arg == L"--port" && !has_port) {
            has_port = true;
            if (!number(next(), result.port) || result.port > 65535)
                invalid();
        } else if (arg == L"--parent-pid" && !result.parent) {
            if (!number(next(), result.parent) || result.parent == 0)
                invalid();
        } else
            invalid();
    }
    if (((has_port || result.parent) && result.mode != Mode::Http) ||
        (result.launch && (result.mode != Mode::Stdio || !result.instance.empty())))
        invalid();
    return result;
}

int run_input(Protocol& protocol, OrcaPipe& pipe, const std::string& single_tool)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const auto type = GetFileType(input);
    if (type == FILE_TYPE_UNKNOWN)
        return 1;
    const bool single = !single_tool.empty();
    std::string legacy, line;
    bool failed = false, discard = false, complete = false;
    int status = 0;
    auto send = [&](Json result) {
        if (result.is_null() || failed)
            return;
        const auto text = result.dump();
        if (text.size() > OutputLimit || !write_stdout(text) || !write_stdout("\n"))
            failed = true;
    };
    auto parse_line = [&] {
        Json value;
        try {
            value = parse(single && line.empty() ? std::string_view("{}") : std::string_view(line));
        } catch (...) {
            if (single)
                throw;
            return send(rpc_error(nullptr, -32700, "Parse error"));
        }
        if (!single)
            return protocol.dispatch(value, legacy, send);
        if (!value.is_object() || !valid_depth(value, 63))
            throw std::runtime_error("Invalid arguments");
        complete = true;
        pipe.call(1, single_tool, value, [&](Json response) {
            status = response.at("isError").get<bool>() ? 2 : 0;
            send(std::move(response));
        });
    };
    // Read raw chunks rather than text-mode stdio to preserve split UTF-8.
    // While stdin is idle, keep pumping the GUI connection for responses.
    std::array<char, 32768> buf;
    while (!failed) {
        if (complete) {
            pipe.pump();
            if (!pipe.pending())
                break;
            Sleep(5);
            continue;
        }
        DWORD count = 0, available = DWORD(buf.size());
        if (type == FILE_TYPE_PIPE) {
            if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
                if (single)
                    parse_line();
                if (complete)
                    continue;
                break;
            }
            pipe.pump(available == 0 && line.empty() && !discard);
            if (!available) {
                Sleep(pipe.pending() ? 5 : 20);
                continue;
            }
        } else {
            pipe.pump();
            if (type == FILE_TYPE_CHAR && pipe.pending()) {
                Sleep(5);
                continue;
            }
        }
        if (!ReadFile(input, buf.data(), std::min(available, DWORD(buf.size())), &count, nullptr) || !count) {
            if (single)
                parse_line();
            if (complete)
                continue;
            break;
        }
        for (DWORD i = 0; i < count && !failed && !complete; ++i) {
            if (buf[i] == '\n') {
                if (!discard)
                    parse_line();
                discard = false;
                line.clear();
            } else if (!discard) {
                if (line.size() == ClientLimit) {
                    if (single)
                        throw std::runtime_error("Arguments too large");
                    send(rpc_error(nullptr, -32600, "Request too large"));
                    discard = true;
                    line.clear();
                } else
                    line += buf[i];
            }
        }
    }
    pipe.shutdown();
    return failed ? 1 : status;
}

int run(const Options& args)
{
    if (args.mode == Mode::Help)
        return write_stdout(
            "snapmaker-orca-mcp [--stdio] [--instance NAME | --launch]\n"
            "snapmaker-orca-mcp --http [--port N] [--parent-pid PID] [--instance NAME]\n"
            "  HTTP requires redirected stdout to a private pipe for the URL and bearer token.\n"
            "snapmaker-orca-mcp --list-tools | --describe NAME\n"
            "snapmaker-orca-mcp --call NAME [--instance NAME]\n"
            "  Single shot. Read one JSON arguments object from stdin. Exit ends the MCP session.\n") ? 0 : 1;
    Catalog catalog;
    if (args.mode == Mode::List)
        return write_stdout(catalog.tools.dump() + "\n") ? 0 : 1;
    if (!args.tool.empty() && !catalog.names.count(args.tool))
        throw std::runtime_error("Unknown tool");
    if (args.mode == Mode::Describe) {
        for (const auto& entry : catalog.tools)
            if (entry.at("name") == args.tool)
                return write_stdout(entry.dump() + "\n") ? 0 : 1;
        return 1;
    }
    OrcaPipe pipe(args.instance, args.launch ? &::orca_launch_if_needed : nullptr);
    Protocol protocol(catalog, pipe);
    if (args.mode == Mode::Http)
        return run_http(protocol, pipe, args.port, args.parent);
    return run_input(protocol, pipe, args.tool);
}
} // namespace orca_agent

int wmain(int argc, wchar_t** argv)
{
    try {
        return orca_agent::run(orca_agent::options(argc, argv));
    } catch (...) {
        std::fputs("Snapmaker Orca MCP failed. Check tools.json, input and options. See --help.\n", stderr);
        return 1;
    }
}
