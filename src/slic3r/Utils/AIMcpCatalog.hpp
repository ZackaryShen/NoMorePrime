#pragma once
#include "AIMcpModelCatalog.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <algorithm>
#include <set>
#include <string>

namespace Slic3r::AIPrintAssistant::McpCommands {
using Json = nlohmann::json;

// Names follow OrcaSlicer 2e7e3535. Only expose routes implemented by the
// Snapmaker editor. This catalog is never included in a provider request.
inline size_t append(Json& tools)
{
    const Json str = {{"type", "string"}}, flag = {{"type", "boolean"}}, idx = {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000}};
    const Json stable_id = {{"type", {"integer", "string"}}, {"minimum", 1}, {"maxLength", 20}};
    const Json any_plate = {{"plate", idx}};
    const Json page      = {{"query", str}, {"offset", idx}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}}}};
    auto       choice    = [](Json values) -> Json { return {{"type", "string"}, {"enum", std::move(values)}}; };
    auto       add = [&](const char* name, bool read, const char* description, Json properties = Json::object(), Json required = nullptr) {
        Json schema = {{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
        if (!required.is_null())
            schema["required"] = std::move(required);
        tools.push_back({{"name", name},
                         {"description", description},
                         {"inputSchema", std::move(schema)},
                         {"annotations", {{"readOnlyHint", read}, {"openWorldHint", false}}}});
    };
    add("tool_list", true, "Search all supported MCP tools and nested operation names. Use tool_describe for exact arguments.", page);
    add("tool_describe", true, "Return the current build's schema for a tool or model operation.", {{"tool", str}}, {"tool"});
    add("tool_call", false, "Call a listed tool by name with its regular arguments and approval checks. No chaining.",
        {{"tool", str}, {"args", {{"type", "object"}}}}, {"tool"});
    add("action_list", true, "List the native selection actions offered by the assistant, with their IDs.");
    add("action_run", false, "Request an action_list ID for the current selection. The slicer applies the active permission mode before dispatch.",
        {{"id", str}, {"context_id", str}}, {"id", "context_id"});
    add("app_state", true, "Workspace readiness, active plate, selection, installed tool count, preset names and assistant state.");
    add("app_wait", true, "Wait asynchronously for a ready or idle workspace. A timeout does not cancel a running job.",
        {{"for", choice({"idle", "ready"})}, {"timeout_s", {{"type", "integer"}, {"minimum", 0}, {"maximum", 50}}}});
    add("preferences_get", true, "Read public UI preferences only (language, user_mode, show_hints and show_splash_screen).",
        {{"keys",
          {{"type", "array"},
           {"minItems", 1},
           {"maxItems", 4},
           {"items", choice({"language", "user_mode", "show_hints", "show_splash_screen"})}}}});
    add("settings_set_mode", false, "Switch the native settings view.", {{"mode", choice({"simple", "advanced"})}},
        {"mode"});
    add("window_open", false, "Open Preferences or request the preset export dialog. Export requires approval.",
        {{"window", choice({"preferences", "preset_bundle"})}}, {"window"});
    add("preset_select", false,
        "Request an installed, compatible process preset. Requires Process scope and the active tool permissions.",
        {{"type", choice({"process", "print"})}, {"name", str}}, {"type", "name"});
    add("preset_save", false,
        "Request the native Save Preset dialog for the approved process or filament scope. Only the user chooses the name.",
        {{"type", choice({"process", "filament"})}}, {"type"});
    add("preset_import", false, "Ask the user to import presets through the native picker.");
    add("preset_export", false, "Ask the user to open the native preset export dialog.");
    add("filament_add", false, "Add one physical filament slot through the sidebar.");
    add("filament_delete", false,
        "Remove a physical filament slot by 1-based index. Native dependency prompts still apply.",
        {{"filament_slot", {{"type", "integer"}, {"minimum", 1}, {"maximum", 256}}}}, {"filament_slot"});
    add("plate_list", true, "Read plates, zero-based indices, names, bounds, object counts, locks and slice state.");
    add("plate_get_settings", true, "Inspect a plate's bed and print sequence settings. Defaults to the active plate.", any_plate);
    add("plate_slice", false, "Slice and check the active plate. Choose other plates with plate_select first.",
        {{"plates", {{"type", {"integer", "string"}}, {"description", "current or the active zero-based plate index"}}}});
    add("plate_slice_stats", true, "Read the active plate's existing slice estimates and warnings.", any_plate);
    add("project_get_settings", true, "Read project bed type, per-plate overrides and active profile names. No file paths or account data.");
    add("plate_set_settings", false, "Open the active plate's settings dialog. The user edits and confirms settings.", any_plate);
    add("preferences_set", false, "Change startup hints or splash screen visibility.",
        {{"values", {{"type","object"},{"properties",{{"show_hints",flag},{"show_splash_screen",flag}}},{"additionalProperties",false}}}},
        {"values"});
    add("object_center", false, "Center one instance on its current bed in the live preview, keeping its height.",
        {{"object",idx},{"object_id",stable_id},{"instance",idx},{"instance_id",stable_id},{"context_id",str}});
    add("object_assemble", false, "Merge the current multi-object selection as parts. Select objects before calling.",
        {{"context_id",str}}, {"context_id"});
    add("object_set_printable", false, "Change one object's printability. Requires one instance.",
        {{"object",idx},{"object_id",stable_id},{"printable",flag},{"context_id",str}},{"printable","context_id"});
    add("part_replace", false, "Request the native Replace with STL picker for the selected part. The user chooses the file.",
        {{"context_id",str}},{"context_id"});
    add("object_reload_from_disk", false, "Ask to reload the selection from its original source. No arbitrary file paths.",
        {{"context_id",str}},{"context_id"});
    add("object_select", false,
        "Select by zero-based index or stable ID. Use objects for a multi-object selection. Optional context_id rejects stale selection.",
        {{"object", idx},
         {"objects", {{"type","array"},{"items",idx},{"minItems",1},{"maxItems",64}}},
         {"object_id", stable_id},
         {"instance", idx},
         {"instance_id", stable_id},
         {"part", idx},
         {"part_id", stable_id},
         {"context_id", str}});
    add("plate_select", false, "Activate a zero-based plate, without slicing.", any_plate, {"plate"});
    add("plate_add", false, "Add a plate and make it active.");
    add("plate_duplicate", false, "Duplicate a plate and its contents.", any_plate);
    add("plate_delete", false, "Remove a plate with the native plate action.", any_plate, {"plate"});
    add("plate_lock", false, "Set a plate's lock state.", {{"plate", idx}, {"locked", flag}}, {"locked"});
    add("plate_rename", false, "Rename a plate.", {{"plate", idx}, {"name", str}}, {"name"});
    add("undo", false, "Undo one workspace step outside of a preview.");
    add("redo", false, "Redo one workspace step outside of a preview.");
    add("project_new", false, "Ask the user to start a new project using the native unsaved-change workflow.");
    add("project_open", false, "Request the native project picker. Only the user chooses the file.");
    add("project_import", false, "Request the native model picker. Only the user chooses files.");
    add("project_save", false, "Request the native Save As dialog. Only the user chooses the destination.");
    add("project_export", false, "Request native STL export. The user chooses where to save.", {{"format", choice({"stl"})}});
    add("view_set", false, "Switch between Prepare and Preview or set a camera direction. Preview requires an existing slice.",
        {{"tab", choice({"prepare", "preview"})}, {"direction", choice({"iso", "top", "bottom", "left", "right", "front", "rear"})}});
    add("window_list", true, "Report slicer main-window state without exposing other windows or their contents.");
    add("window_set", false, "Raise, restore, minimize or maximize the main slicer window.",
        {{"state", choice({"normal", "maximized", "minimized"})}, {"raise", flag}});
    add("window_screenshot", false,
        "With user approval, render an isometric PNG of printable objects on the active plate. Requires Prepare and at least one "
        "printable object. Excludes the bed, windows and chat.",
        {{"target", choice({"canvas"})}, {"max_dim", {{"type", "integer"}, {"minimum", 128}, {"maximum", 1024}}}});
    Json preset    = page;
    preset["type"] = choice({"process", "print", "filament", "printer"});
    add("preset_list", true, "Browse installed or visible preset names. No network credentials or private configuration are returned.",
        preset);
    add("printer_list_models", true, "List locally available printer profiles and nozzle sizes.", page);
    Json settings         = page;
    settings["object_id"] = str;
    settings["type"]      = choice({"object", "process", "filament"});
    settings["category"]  = str;
    add("settings_list", true, "Page through public setting metadata and values in the active scope. Use request_edit_scope to switch.",
        settings);
    add("settings_list_pages", true, "List available setting categories in the current scope.", {{"object_id", str}});
    add("settings_get", true, "Read specific public setting keys in the active scope. Returns a context ID for proposals.",
        {{"object_id", str}, {"keys", {{"type", "array"}, {"minItems", 1}, {"maxItems", 64}, {"items", str}}}}, {"keys"});
    add("settings_set", false,
        "Preview values requested by the user. Provide a reason and the user's actual request. For other bases use propose_settings.",
        {{"context_id", str},
         {"object_id", str},
         {"values", {{"type", "object"}}},
         {"why", str},
         {"reference", str},
         {"impact", choice({"small", "medium", "large"})}},
        {"context_id", "values", "why", "reference", "impact"});
    const auto first_model = tools.size();
    add_mcp_model_tools(tools);
    return first_model;
}

inline Json page(const Json& items, const Json& args)
{
    const size_t start = std::min(items.size(), args.value("offset", size_t(0)));
    const size_t end   = std::min(items.size(), start + std::min(size_t(100), args.value("limit", size_t(30))));
    return {{"items", Json(items.begin() + start, items.begin() + end)}, {"offset", start}, {"total", items.size()}};
}

inline bool matches(std::string text, const Json& args)
{
    std::string query = args.value("query", "");
    auto        lower = [](unsigned char ch) -> char { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; };
    std::transform(text.begin(), text.end(), text.begin(), lower);
    std::transform(query.begin(), query.end(), query.begin(), lower);
    return text.find(query) != std::string::npos;
}

// Check shape before converting to C++ indices. The original assistant tools
// have their own stricter parsers and must keep accepting their existing inputs.
inline void validate(const Json& value, const Json& schema, const std::string& field)
{
    auto fail    = [&]() { throw std::runtime_error("Invalid MCP argument: " + field); };
    auto accepts = [&](const Json& t) {
        return (t == "string" && value.is_string()) || (t == "boolean" && value.is_boolean()) ||
               (t == "integer" && value.is_number_integer()) || (t == "number" && value.is_number()) ||
               (t == "object" && value.is_object()) || (t == "array" && value.is_array()) || (t == "null" && value.is_null());
    };
    if (schema.contains("anyOf")) {
        bool valid = false;
        for (const auto& candidate : schema.at("anyOf")) {
            try {
                validate(value, candidate, field);
                valid = true;
                break;
            } catch (const std::runtime_error&) {}
        }
        if (!valid)
            fail();
    }
    if (schema.contains("type")) {
        const auto& type = schema.at("type");
        if (!(type.is_array() ? std::any_of(type.begin(), type.end(), accepts) : accepts(type)))
            fail();
    }
    if (schema.contains("enum") && std::find(schema.at("enum").begin(), schema.at("enum").end(), value) == schema.at("enum").end())
        fail();
    if (value.is_number()) {
        const double n = value.get<double>();
        if (!std::isfinite(n) || (schema.contains("minimum") && n < schema.at("minimum").get<double>()) ||
            (schema.contains("maximum") && n > schema.at("maximum").get<double>()))
            fail();
    }
    if (value.is_string()) {
        const auto& s = value.get_ref<const std::string&>();
        if (s.find('\0') != std::string::npos || s.size() < schema.value("minLength", size_t(0)) ||
            s.size() > schema.value("maxLength", size_t(8192)))
            fail();
    }
    if (value.is_array()) {
        if (value.size() < schema.value("minItems", size_t(0)) || value.size() > schema.value("maxItems", size_t(1000)))
            fail();
        if (schema.contains("items"))
            for (const auto& item : value)
                validate(item, schema.at("items"), field);
    }
    if (value.is_object() && schema.contains("properties")) {
        const auto& props = schema.at("properties");
        for (const auto& key : schema.value("required", Json::array()))
            if (!value.contains(key.get<std::string>()))
                throw std::runtime_error("Missing MCP argument: " + key.get<std::string>());
        for (const auto& [key, v] : value.items())
            if (props.contains(key))
                validate(v, props.at(key), key);
            else if (schema.contains("additionalProperties") && schema.at("additionalProperties") == false)
                throw std::runtime_error("Unexpected MCP argument: " + key.substr(0, 100));
    }
}

// A dispatcher is only an alternate spelling. Resolve once and pass the same
// target and schema to validation, consent checks and execution in both clients.
inline const Json& resolve_call(const Json& tools, std::string& name, Json& args)
{
    const auto lookup = [&]() -> const Json& {
        const auto it = std::find_if(tools.begin(), tools.end(), [&](const Json& def) { return def.at("name") == name; });
        if (it == tools.end())
            throw std::runtime_error("Unknown tool. Inspect tool_list.");
        return *it;
    };
    if (!args.is_object())
        throw std::runtime_error("Tool arguments must be a JSON object.");
    if (name == "tool_call") {
        validate(args, lookup().at("inputSchema"), name);
        const auto target = args.at("tool").get<std::string>();
        if (target == "tool_call")
            throw std::runtime_error("Recursive tool calls are not supported.");
        name = target;
        args = args.value("args", Json::object());
    }
    return lookup();
}

inline Json settings_proposal(const Json& args)
{
    const Json& values = args.at("values");
    if (values.empty() || values.size() > 64)
        throw std::runtime_error("Supply 1 to 64 requested settings.");
    Json changes = Json::array();
    for (const auto& [key, value] : values.items()) {
        if (!(value.is_string() || value.is_number() || value.is_boolean() || value.is_array()))
            throw std::runtime_error("Invalid setting value.");
        changes.push_back({{"key", key},
                           {"value", value.is_array() ? Json(value.dump()) : value},
                           {"why", args.at("why")},
                           {"basis", "user_request"},
                           {"reference", args.at("reference")},
                           {"impact", args.at("impact")}});
    }
    return {{"schema_version", 2},          {"context_id", args.at("context_id")}, {"object_id", args.value("object_id", "")},
            {"outcome", "propose_changes"}, {"explanation", args.at("why")},       {"changes", std::move(changes)}};
}
} // namespace Slic3r::AIPrintAssistant::McpCommands
