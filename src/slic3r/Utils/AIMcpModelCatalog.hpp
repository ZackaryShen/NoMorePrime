#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace Slic3r::AIPrintAssistant {

// MCP clients can use Orca's project indexes, or the stable IDs returned by
// get_model_context. Keep these aliases out of the model provider's tool budget.
inline void add_mcp_model_tools(nlohmann::json& tools)
{
    using json = nlohmann::json;
    const json none = json::object();
    const json index = {{"type", "integer"}, {"minimum", 0}, {"maximum", 2147483647}};
    const json id = {{"anyOf", {{{"type", "integer"}, {"minimum", 1}}, {{"type", "string"}, {"maxLength", 20}}}},
                     {"description", "Stable decimal ID. If also specifying an index, both must identify the same item."}};
    const json number = {{"type", "number"}};
    const json flag = {{"type", "boolean"}};
    const json label = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
    const auto choices = [](const json& items) -> json { return {{"type", "string"}, {"enum", items}}; };
    const auto array = [](const json& item, int min_items, int max_items) -> json {
        return {{"type", "array"}, {"items", item}, {"minItems", min_items}, {"maxItems", max_items}};
    };
    const json xyz = array(number, 3, 3);
    const json pair = array(array(index, 2, 2), 1, 1);
    const json types = choices({"part", "negative", "modifier", "support_blocker", "support_enforcer"});
    const auto add = [&](const char* name, std::string description, json fields, json required, bool read = false) {
        if (!read)
            fields["context_id"] = {{"type", "string"}, {"description", "Optional snapshot guard from object_list, filament_list or get_model_context."}};
        if (fields.contains("object"))
            description += " Target by zero-based index or stable ID. A plural target accepts one entry.";
        json schema = {{"type", "object"}, {"properties", std::move(fields)}, {"additionalProperties", false}};
        if (!required.empty())
            schema["required"] = std::move(required);
        tools.push_back({{"name", name}, {"description", std::move(description)}, {"inputSchema", std::move(schema)},
                         {"annotations", {{"readOnlyHint", read}, {"openWorldHint", false}}}});
    };
    const auto target = [&](json fields, bool parts = false, bool instances = false) {
        fields["object"] = index;
        fields["object_id"] = id;
        fields["objects"] = array(index, 1, 1);
        if (parts) {
            fields["part"] = index;
            fields["part_id"] = fields["volume_id"] = id;
            fields["parts"] = pair;
        }
        if (instances) {
            fields["instance"] = index;
            fields["instance_id"] = id;
            fields["instances"] = pair;
        }
        return fields;
    };
    add("object_list", "List objects by plate with zero-based indexes, stable IDs, sizes and instance membership. "
                       "detail includes parts, transforms, bounds and overrides. World coordinates in mm.",
        {{"plate", index}, {"detail", flag}, {"offset", index}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}, {}, true);
    add("filament_list", "List physical and mixed filaments with one-based slots, colours, presets and available mix data.", none, {}, true);
    add("filament_add_mixed", "Preview a mix of distinct one-based physical slots with whole percentages totalling 100. "
                              "Omit both arrays to request the interactive mixing dialog.",
        {{"components", array({{"type", "integer"}, {"minimum", 1}, {"maximum", 64}}, 2, 16)},
         {"ratios", array({{"type", "integer"}, {"minimum", 1}, {"maximum", 99}}, 2, 16)}}, {});
    json primitive = {{"shape", choices({"cube", "cylinder", "cone", "disc", "sphere", "wedge"})},
                      {"size", array({{"type", "number"}, {"minimum", 0.1}, {"maximum", 2000}}, 1, 3)},
                      {"position", xyz}, {"name", label}};
    const std::string sizes = " Sizes in mm are [x,y,z] for cube/wedge, [diameter] for sphere, [diameter,height] for round shapes.";
    json place = primitive;
    place["plate"] = index;
    add("object_add_primitive", "Preview a new solid on the active plate. Optional position sets its XY centre and it rests on the bed." + sizes,
        place, {"shape", "size"});
    primitive["type"] = types;
    add("part_add", "Preview a primitive on an existing object. Position is the centre in world mm, defaulting to the object's centre." + sizes,
        target(primitive), {"type", "shape", "size"});
    add("part_change_type", "Preview changing one existing part's type. Requires a part target.", target({{"type", types}}, true), {"type"});
    add("object_add_text", "Preview editable text on a flat face of an existing object. Negative means engraved. Sizes in mm.",
        target({{"text", label}, {"type", choices({"part", "negative"})},
                {"face", choices({"top", "bottom", "front", "back", "left", "right"})}, {"height_mm", number}, {"depth_mm", number},
                {"bold", flag}, {"offset_mm", array(number, 2, 2)}, {"rotation_degrees", number}}, false, true), {"text"});
    add("object_rename", "Preview a new name for one object or part.", target({{"name", label}}, true), {"name"});
    add("object_delete", "Preview deletion of one explicit whole object or part.", target(none, true), {});
    add("object_drop", "Preview placing all instances of one object on the bed.", target(none), {});
    add("object_mirror", "Preview mirroring a part or instance about its centre along a world axis. Default instance 0.",
        target({{"axis", choices({"x", "y", "z"})}}, true, true), {"axis"});
    add("object_transform", "Preview one transform per call on an instance (default 0) or part. World axes, mm and degrees. "
                            "translate is relative or absolute, position absolute, rotate and scale relative, size sets world extents. "
                            "Defaults to dropping the object to the bed. plate moves an instance to the same position on another plate.",
        target({{"translate", xyz}, {"position", xyz}, {"rotate", xyz}, {"scale", {{"anyOf", {number, xyz}}}},
                {"size", xyz}, {"plate", index}, {"mode", choices({"relative", "absolute"})}, {"drop_to_bed", flag}}, true, true), {});
    add("object_clone", "Preview 1–20 copies of a whole object. Default offset is its width plus 5 mm along X. Arrange separately.",
        target({{"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 20}}}, {"offset_mm", xyz}, {"arrange", {{"type", "boolean"}, {"enum", {false}}}}}), {});
    add("object_set_variable_layer_height", "Preview restoring uniform layer height for one object.",
        target({{"action", choices({"reset"})}}), {"action"});
    add("object_cut", "Preview a cut by height z in mm or world plane, with native placement of kept pieces. "
                      "Omit both to request the interactive Cut editor.",
        target({{"z", number}, {"plane", {{"type", "object"}, {"properties", {{"point", xyz}, {"normal", xyz}}},
                                          {"required", {"point", "normal"}}, {"additionalProperties", false}}},
                {"keep", choices({"both", "upper", "lower"})}}, false, true), {});
    add("object_split", "Preview splitting a disconnected part into parts (name the part when several exist), "
                        "or request interactive Split to Objects for the entire object.",
        target({{"into", choices({"objects", "parts"})}}, true), {"into"});
    add("object_paint", "Request the interactive painting editor on one instance.",
        target({{"type", choices({"supports", "seam", "color", "fuzzy_skin"})}}, false, true), {"type"});
    add("object_measure", "Request interactive Measure on an object, instance or part. Omit the target for the current selection.",
        target(none, true, true), {});
    add("object_simplify", "Request the interactive Simplify editor. Specify a part if the object has several.", target(none, true), {});
    add("part_boolean", "Request the interactive Mesh Boolean editor on an object or the current selection.", target(none), {});
    add("object_lay_on_face", "Request interactive Lay on Face for an instance.", target(none, false, true), {});
    add("object_set_brim_ears", "Request interactive Brim Ears for an instance.", target(none, false, true), {});
    add("object_fix", "Request native Windows mesh repair for one object or part. Requires user interaction.", target(none, true), {});
    add("object_separate_instances", "Request native separation of all instances of one object. Requires user interaction.", target(none), {});
    add("object_scale_to_fit", "Request native Scale to Fit Print Volume for one object. Requires user interaction.", target(none), {});
    add("object_auto_orient", "Request native auto-orient for one object. Requires user interaction.", target(none), {});
    add("object_arrange", "Request native Arrange with the current workspace options. With fill_object, request Fill Bed with instances instead. "
                          "Requires user interaction.",
        {{"fill_object", index}, {"fill_object_id", id}, {"fill_with", choices({"instances"})}}, {});
}

} // namespace Slic3r::AIPrintAssistant
