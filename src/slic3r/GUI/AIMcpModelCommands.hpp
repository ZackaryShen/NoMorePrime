#pragma once

#include "AIModelTools.hpp"
#include "GUI_App.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "libslic3r/AIModelTools.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/Utils/AIMcpCatalog.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Slic3r::GUI {
namespace mcp_model {
using json = nlohmann::json;

// A provider can return several calls in one response. Deleting, splitting
// or replacing a part in one call must never retarget the next call by index.
inline std::vector<size_t> model_index_order(const Model& model)
{
    std::vector<size_t> order;
    for (const auto* object : model.objects) {
        order.push_back(object->id().id);
        order.push_back(object->instances.size());
        for (const auto* instance : object->instances)
            order.push_back(instance->id().id);
        order.push_back(object->volumes.size());
        for (const auto* part : object->volumes)
            order.push_back(part->id().id);
    }
    return order;
}

inline bool uses_model_index(const json& args)
{
    for (const char* key : {"object", "objects", "part", "parts", "instance", "instances", "fill_object"})
        if (args.contains(key))
            return true;
    return false;
}

inline json xyz(const Vec3d& v) { return json::array({v.x(), v.y(), v.z()}); }
inline Vec3d vector3(const json& v) { return Vec3d(v.at(0).get<double>(), v.at(1).get<double>(), v.at(2).get<double>()); }
inline json box(const BoundingBoxf3& b)
{
    if (!b.defined)
        return nullptr;
    return {{"min", xyz(b.min)}, {"max", xyz(b.max)}, {"size", xyz(b.size())}};
}

inline json describe_object(const ModelObject& object, size_t index, bool detail)
{
    const auto* extruder = object.config.option("extruder");
    const auto bounds = object.instances.empty() ? json(nullptr) : box(object.instance_bounding_box(size_t(0)));
    json row = {{"index", index}, {"id", object.id().id}, {"name", object.name}, {"filament", extruder ? extruder->getInt() : 0},
                {"part_count", object.volumes.size()}, {"size", bounds.is_null() ? json(nullptr) : bounds.at("size")}};
    if (!detail)
        return row;
    row["bbox"] = bounds;
    row["brim_ears"] = object.brim_points.size();
    row["overrides"] = object.config.keys();
    row["variable_layer_height"] = !object.layer_height_profile.empty();
    row["parts"] = json::array();
    for (const auto* v : object.volumes) {
        const char* type = v->is_model_part() ? "part" : v->is_negative_volume() ? "negative" : v->is_modifier() ? "modifier" :
                           v->is_support_blocker() ? "support_blocker" : v->is_support_enforcer() ? "support_enforcer" : "other";
        json part = {{"index", row["parts"].size()}, {"id", v->id().id}, {"name", v->name}, {"type", type},
                     {"filament", v->extruder_id()}, {"triangles", v->mesh().its.indices.size()},
                     {"rotation_deg", xyz(v->get_rotation() * (180. / PI))}, {"scale", xyz(v->get_scaling_factor())},
                     {"mirrored", v->is_left_handed()}};
        if (!object.instances.empty()) {
            const Transform3d world = object.instances.front()->get_matrix() * v->get_matrix();
            part["position"] = xyz(world.translation());
            part["bbox"] = box(v->mesh().transformed_bounding_box(world));
        }
        row["parts"].push_back(std::move(part));
    }
    return row;
}

inline json list_objects(Plater& plater, const json& args)
{
    auto& plates = plater.get_partplate_list();
    const int only = args.value("plate", -1);
    if (only >= plates.get_plate_count())
        throw std::runtime_error("Plate index out of range.");
    const bool detail = args.value("detail", false);
    const size_t offset = args.value("offset", size_t(0)), limit = args.value("limit", size_t(200));
    json result = {{"plates", json::array()}};
    for (int i = 0; i < plates.get_plate_count(); ++i)
        if (only < 0 || i == only)
            result["plates"].push_back({{"index", i}, {"name", plates.get_plate(i)->get_plate_name()}, {"objects", json::array()}});
    if (only < 0)
        result["outside"] = json::array();
    size_t total = 0;
    const auto& objects = plater.model().objects;
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto& object = *objects[i];
        std::map<int, std::vector<size_t>> groups;
        for (size_t j = 0; j < object.instances.size(); ++j) {
            const int plate = plates.find_instance(int(i), int(j));
            const int group = plate >= 0 && plate < plates.get_plate_count() ? plate : -1;
            if (only < 0 || group == only)
                groups[group].push_back(j);
        }
        if (object.instances.empty() && only < 0)
            groups[-1] = {};
        if (groups.empty())
            continue;
        ++total;
        if (total <= offset || total - offset > limit)
            continue;
        const auto summary = describe_object(object, i, detail);
        for (const auto& [plate, indexes] : groups) {
            auto row = summary;
            row["instances"] = json::array();
            if (!detail)
                row["instance_ids"] = json::array();
            for (size_t j : indexes) {
                const auto& inst = *object.instances[j];
                if (detail)
                    row["instances"].push_back({{"index", j}, {"id", inst.id().id}, {"offset", xyz(inst.get_offset())},
                                                {"scale", xyz(inst.get_scaling_factor())}, {"mirrored", inst.is_left_handed()},
                                                {"rotation_deg", xyz(inst.get_rotation() * (180. / PI))}, {"printable", inst.printable},
                                                {"bbox", box(object.instance_bounding_box(j))}});
                else {
                    row["instances"].push_back(j);
                    row["instance_ids"].push_back(inst.id().id);
                }
            }
            auto& rows = plate < 0 ? result.at("outside") : result.at("plates").at(only < 0 ? plate : 0).at("objects");
            rows.push_back(std::move(row));
        }
    }
    result["total"] = total;
    result["offset"] = std::min(offset, total);
    if (offset + limit < total)
        result["next_offset"] = offset + limit;
    return result;
}

inline json list_filaments(const json& filaments)
{
    const auto& bundle = *wxGetApp().preset_bundle;
    const auto physical = size_t(std::count_if(filaments.begin(), filaments.end(), [](const json& f) { return f.at("kind") == "physical"; }));
    json rows = json::array();
    for (const auto& f : filaments) {
        const auto slot = f.at("id").get<size_t>();
        const bool mixed = f.at("kind") == "mixed";
        json row = {{"filament_slot", slot}, {"mixed", mixed}, {"colour", f.at("color")}};
        if (mixed) {
            const auto* mix = bundle.mixed_filaments.mixed_filament_from_id(unsigned(slot), physical);
            if (mix) {
                const auto def = mixed_filament_definition_from_legacy_row(*mix, physical);
                row["components"] = json::array();
                row["ratios"] = json::array();
                for (const auto& component : def.recipe.blend.components) {
                    row["components"].push_back(component.filament.id);
                    row["ratios"].push_back(component.percent);
                }
            }
            row["gradient"] = f.at("gradient");
            row["pattern"] = f.at("pattern");
        } else if (slot > 0 && slot <= bundle.filament_presets.size()) {
            const auto& name = bundle.filament_presets[slot - 1];
            row["preset"] = name;
            if (const auto* preset = bundle.filaments.find_preset(name)) {
                const auto* types = preset->config.option<ConfigOptionStrings>("filament_type");
                if (types && !types->values.empty())
                    row["type"] = types->values.front();
            }
        }
        rows.push_back(std::move(row));
    }
    return {{"filaments", std::move(rows)}};
}

// A numeric index is relative to the current project, never a fallback for
// a missing stable ID. A part or instance ID is looked up only in its parent.
template<class Items> inline int resolve(const Items& items, const json& args, const std::string& key, int fallback = -1)
{
    const auto id_key = key + "_id";
    int index = args.value(key, -1);
    if (index >= 0 && size_t(index) >= items.size())
        throw std::runtime_error(key + " index out of range. Read object_list again.");
    if (args.contains(id_key)) {
        const auto& v = args.at(id_key);
        const auto id = v.is_string() ? v.get<std::string>() : v.dump();
        const auto found = std::find_if(items.begin(), items.end(), [&](const auto* item) { return std::to_string(item->id().id) == id; });
        if (found == items.end() || (index >= 0 && items[index] != *found))
            throw std::runtime_error(id_key + " no longer matches. Read object_list again.");
        index = int(found - items.begin());
    }
    return index >= 0 ? index : fallback;
}

inline void normalize_target(json& args)
{
    const int groups = int(args.contains("objects")) + int(args.contains("instances")) + int(args.contains("parts"));
    if (groups > 1 || (groups && (args.contains("object") || args.contains("part") || args.contains("instance"))))
        throw std::runtime_error("Use only one target. A plural target accepts a single entry.");
    if (args.contains("objects"))
        args["object"] = args.at("objects").at(0);
    for (const std::string key : {"part", "instance"})
        if (args.contains(key + "s")) {
            const auto& pair = args.at(key + "s").at(0);
            args["object"] = pair.at(0);
            args[key] = pair.at(1);
        }
    if (args.contains("volume_id")) {
        if (args.contains("part_id"))
            throw std::runtime_error("Use either part_id or volume_id.");
        args["part_id"] = args.at("volume_id");
    }
    if (args.contains("fill_object"))
        args["object"] = args.at("fill_object");
    if (args.contains("fill_object_id"))
        args["object_id"] = args.at("fill_object_id");
}

inline json primitive(const json& a, bool new_object)
{
    const auto shape = a.at("shape").get<std::string>();
    const auto& size = a.at("size");
    const size_t length = shape == "sphere" ? 1 : shape == "cube" || shape == "wedge" ? 3 : 2;
    if (size.size() != length)
        throw std::runtime_error("Expected " + std::to_string(length) + " size values for " + shape + ".");
    const Vec3d dims = length == 3 ? vector3(size) : Vec3d(size.at(0).get<double>(), size.at(0).get<double>(), size.back().get<double>());
    json p = {{"shape", shape == "disc" ? "cylinder" : shape}, {"size_mm", xyz(dims)}, {"name", a.value("name", shape)}};
    if (a.contains("position")) {
        Vec3d centre = vector3(a.at("position"));
        if (new_object)
            centre.z() = dims.z() * 0.5;
        p["position_mm"] = xyz(centre);
    }
    if (!new_object)
        p["type"] = a.at("type");
    return p;
}

inline json transform(Plater& plater, const json& a, int oi, int vi, int ii)
{
    const auto& object = *plater.model().objects[oi];
    const auto& inst = *object.instances[ii];
    const bool absolute = a.value("mode", "relative") == "absolute";
    std::string mode;
    for (const auto* key : {"translate", "position", "rotate", "scale", "size", "plate"})
        if (a.contains(key)) {
            if (!mode.empty())
                throw std::runtime_error("Specify one transform per call.");
            mode = key;
        }
    if (mode.empty())
        throw std::runtime_error("Supply translate, position, rotate, scale, size or plate.");
    json value = a.at(mode);
    if (mode == "plate") {
        if (vi >= 0)
            throw std::runtime_error("Only an instance can move between plates.");
        auto& plates = plater.get_partplate_list();
        const int from = plates.find_instance(oi, ii), to = value.get<int>();
        if (from < 0 || from >= plates.get_plate_count() || to >= plates.get_plate_count())
            throw std::runtime_error("Moving between plates requires a valid source and destination.");
        value = xyz(plates.get_plate(to)->get_origin() - plates.get_plate(from)->get_origin());
        mode = "move";
    } else if (mode == "position" || mode == "translate") {
        if (absolute || mode == "position") {
            Vec3d origin = inst.get_offset();
            if (vi >= 0)
                origin = (inst.get_matrix() * object.volumes[vi]->get_matrix()).translation();
            value = xyz(vector3(value) - origin);
        }
        mode = "move";
    } else if (absolute && (mode == "rotate" || mode == "scale"))
        throw std::runtime_error("Use relative rotation or scale. Use size for absolute world dimensions.");
    else if (mode == "scale" && value.is_number())
        value = json::array({value, value, value});
    return {{"mode", mode}, {"value", value}, {"drop_to_bed", a.value("drop_to_bed", true)}};
}

} // namespace mcp_model

// Reads finish here. A write only becomes a proposal. It still passes through
// the same parser, draft checks, preview or handoff as propose_model_operation.
inline bool map_model_alias(Plater& plater, std::string& name, nlohmann::json& args, nlohmann::json& result)
{
    using json = nlohmann::json;
    const auto context = ai_model_context(plater);
    if (args.contains("context_id") && args.at("context_id") != context.id)
        throw std::runtime_error("The project or selection changed. Read object_list or filament_list again.");
    if (name == "object_list" || name == "filament_list") {
        result = name == "object_list" ? mcp_model::list_objects(plater, args) : mcp_model::list_filaments(context.data.at("filaments"));
        result["context_id"] = context.id;
        name.clear();
        return true;
    }

    mcp_model::normalize_target(args);
    const auto& objects = plater.model().objects;
    const int oi = mcp_model::resolve(objects, args, "object");
    const auto* object = oi >= 0 ? objects[oi] : nullptr;
    if (!object && (args.contains("part") || args.contains("part_id") || args.contains("instance") || args.contains("instance_id") ||
                    (name != "object_add_primitive" && name != "filament_add_mixed" && name != "object_arrange" &&
                     name != "object_measure" && name != "part_boolean")))
        throw std::runtime_error("Specify one object or object_id from object_list.");
    int vi = object ? mcp_model::resolve(object->volumes, args, "part") : -1;
    const int ii = object ? mcp_model::resolve(object->instances, args, "instance", object->instances.empty() ? -1 : 0) : -1;
    if (object && ii < 0)
        throw std::runtime_error("This object has no instances.");
    if ((name == "object_simplify" || (name == "object_split" && args.at("into") == "parts")) &&
        vi < 0 && object->volumes.size() == 1)
        vi = 0;
    if ((name == "part_change_type" || name == "object_simplify" || (name == "object_split" && args.at("into") == "parts")) && vi < 0)
        throw std::runtime_error("Specify one part or part_id from object_list with detail enabled.");

    const auto propose = [&](const std::string& operation, json parameters, bool instance = false) {
        if (instance && object)
            parameters["instance_id"] = std::to_string(object->instances[ii]->id().id);
        const std::string object_id = object ? std::to_string(object->id().id) : "";
        const std::string volume_id = vi >= 0 ? std::to_string(object->volumes[vi]->id().id) : "";
        args = {{"context_id", context.id}, {"operation", operation}, {"object_id", object_id}, {"volume_id", volume_id},
                {"parameters", std::move(parameters)}};
        name = "propose_model_operation";
        return true;
    };
    const auto editor = [&](const std::string& tool, bool instance = true) {
        return propose("open_editor", {{"editor", tool}}, instance);
    };
    const auto native = [&](const char* action) { return propose("native_action", {{"action", action}}); };
    if (name == "filament_add_mixed") {
        if (args.contains("components") != args.contains("ratios"))
            throw std::runtime_error("Supply both components and ratios, or neither to open the mixing dialog.");
        if (!args.contains("components"))
            return editor("color_mixing", false);
        return propose("create_mix", {{"components", args.at("components")}, {"percentages", args.at("ratios")}, {"distribution", "layer_cycle"}});
    }
    if (name == "object_add_primitive" || name == "part_add") {
        if (args.contains("plate") && args.at("plate") != plater.get_partplate_list().get_curr_plate_index())
            throw std::runtime_error("Select the target plate first. New primitives use the active plate.");
        if (object && object->instances.size() != 1)
            throw std::runtime_error("Add a part to an object with a single instance.");
        return propose("add_primitive", mcp_model::primitive(args, !object), object != nullptr);
    }
    if (name == "part_change_type")
        return propose("set_part_type", {{"type", args.at("type")}});
    if (name == "object_add_text") {
        json p = {{"text", args.at("text")}, {"mode", args.value("type", "part") == "negative" ? "engraved" : "raised"},
                  {"face", args.value("face", "top")}, {"height_mm", args.value("height_mm", 5.)}, {"depth_mm", args.value("depth_mm", 1.)}};
        for (const auto* key : {"bold", "offset_mm", "rotation_degrees"})
            if (args.contains(key))
                p[key] = args.at(key);
        return propose("add_text", std::move(p), true);
    }
    if (name == "object_delete")
        return propose("delete", json::object());
    if (name == "object_rename")
        return propose("rename", {{"name", args.at("name")}});
    if (name == "object_drop")
        return propose("drop_to_bed", json::object());
    if (name == "object_mirror") {
        const auto& axis = args.at("axis");
        return propose("transform", {{"mode", "mirror"}, {"value", {axis == "x" ? -1 : 1, axis == "y" ? -1 : 1, axis == "z" ? -1 : 1}}}, true);
    }
    if (name == "object_transform")
        return propose("transform", mcp_model::transform(plater, args, oi, vi, ii), true);
    if (name == "object_clone") {
        const json offset = args.contains("offset_mm") ? args.at("offset_mm") : json::array({object->bounding_box_exact().size().x() + 5., 0, 0});
        return propose("duplicate", {{"count", args.value("count", 1)}, {"offset_mm", offset}});
    }
    if (name == "object_set_variable_layer_height")
        return propose("reset_layer_heights", json::object());
    if (name == "object_cut") {
        if (args.contains("z") && args.contains("plane"))
            throw std::runtime_error("Supply either z or plane.");
        if (!args.contains("z") && !args.contains("plane")) {
            if (args.contains("keep"))
                throw std::runtime_error("Supply z or plane with keep.");
            return editor("cut");
        }
        json cut = {{"keep", args.value("keep", "both")}};
        if (args.contains("z")) {
            cut["position_mm"] = {0, 0, args.at("z")};
            cut["normal"] = {0, 0, 1};
        } else {
            cut["position_mm"] = args.at("plane").at("point");
            cut["normal"] = args.at("plane").at("normal");
        }
        return propose("cut", std::move(cut), true);
    }
    if (name == "object_split") {
        if (args.at("into") == "parts")
            return propose("split_parts", json::object());
        if (vi >= 0)
            throw std::runtime_error("Split to Objects acts on the whole object. Omit the part.");
        return native("split_objects");
    }
    if (name == "object_paint") {
        const auto type = args.at("type").get<std::string>();
        return editor(type == "color" ? "color_paint" : type);
    }
    if (name == "object_measure")
        return editor("measure", vi >= 0 || args.contains("instance") || args.contains("instance_id"));
    if (name == "object_simplify")
        return editor("simplify");
    if (name == "part_boolean")
        return editor("boolean", false);
    if (name == "object_lay_on_face")
        return editor("lay_flat");
    if (name == "object_set_brim_ears")
        return editor("brim_ears");
    if (name == "object_fix")
        return editor("repair", vi >= 0);
    if (name == "object_separate_instances")
        return native("split_instances");
    if (name == "object_scale_to_fit")
        return native("fit_to_bed");
    if (name == "object_auto_orient") {
        if (!object->printable)
            throw std::runtime_error("Select a printable object for auto-orientation.");
        return native("orient");
    }
    if (name == "object_arrange") {
        if (!object && args.contains("fill_with"))
            throw std::runtime_error("Supply fill_object or fill_object_id to fill the bed.");
        return native(object ? "fill_bed" : "arrange");
    }
    throw std::runtime_error("Unsupported model command.");
}

} // namespace Slic3r::GUI
