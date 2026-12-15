#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r::AIPrintAssistant::McpClientPolicy {

// Emit only literal identifiers. A wildcard in a permission rule could affect unrelated servers.
inline void check_identifier(const std::string& value)
{
    if (value.empty() || value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        throw std::invalid_argument("Invalid MCP permission identifier");
}

inline std::vector<std::string> prompt_tools(const nlohmann::json& tools, const std::string& server)
{
    check_identifier(server);
    std::vector<std::string> names;
    for (const auto& tool : tools) {
        const auto& name = tool.at("name").get_ref<const std::string&>();
        check_identifier(name);
        // Keep unknown or missing classifications behind the same prompt as sensitive tools.
        if (tool.contains("_meta")) {
            const auto& meta = tool.at("_meta");
            const auto level = meta.find("com.snapmaker/riskLevel");
            if (level != meta.end() && (*level == "low" || *level == "medium"))
                continue;
        }
        names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// These keys belong inside the existing [mcp_servers.<server>] table.
inline std::string codex_toml(const nlohmann::json& tools, const std::string& server)
{
    std::string result = "default_tools_approval_mode = \"writes\"\n";
    for (const auto& name : prompt_tools(tools, server))
        result += "tools." + name + ".approval_mode = \"prompt\"\n";
    return result;
}

inline std::string claude_settings(const nlohmann::json& tools, const std::string& server)
{
    auto ask = nlohmann::json::array();
    for (const auto& name : prompt_tools(tools, server))
        ask.push_back("mcp__" + server + "__" + name);
    return nlohmann::json{{"permissions", {{"ask", ask}}}}.dump(2) + "\n";
}

} // namespace Slic3r::AIPrintAssistant::McpClientPolicy
