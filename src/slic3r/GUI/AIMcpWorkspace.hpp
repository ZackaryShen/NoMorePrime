#pragma once

#include "AIMcpModelCommands.hpp"
#include "Gizmos/GLGizmosManager.hpp"
#include "Jobs/Worker.hpp"
#include "Camera.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "slic3r/Utils/AIPlateView.hpp"
#include "slic3r/Utils/AIToolPermissions.hpp"
#include "slic3r/Utils/AIMcpCatalog.hpp"
#include "slic3r/Utils/AIMcpToolRisks.hpp"
#include <wx/base64.h>
#include <wx/mstream.h>

namespace Slic3r::GUI::mcp_workspace {
using Json         = nlohmann::json;
namespace Commands = AIPrintAssistant::McpCommands;

// Discovery is a view of the same policy the dispatcher enforces. A blocked
// nested edit must not reappear in the action menu or the editor list.
using ToolPolicy = AIPrintAssistant::Permissions::Policy;

inline bool operation_available(const ToolPolicy& policy, const std::string& operation, const Json& parameters = Json::object(),
                                const std::string& object_id = {})
{
    return policy.allows_call("propose_model_operation",
                              {{"operation", operation}, {"parameters", parameters}, {"object_id", object_id}});
}

inline Json visible_operations(const ToolPolicy& policy, Json catalog)
{
    Json visible = Json::array();
    if (!policy.allows("propose_model_operation"))
        return visible;
    for (auto& entry : catalog) {
        const auto id = entry.at("operation").get<std::string>();
        if (id == "native_action" || id == "open_editor") {
            const char* field = id == "native_action" ? "action" : "editor";
            auto& options = entry.at("parameters").at("properties").at(field).at("enum");
            options.erase(std::remove_if(options.begin(), options.end(), [&](const Json& value) {
                return !operation_available(policy, id, {{field, value}});
            }), options.end());
            if (options.empty())
                continue;
        } else if (!operation_available(policy, id) &&
                   !(id == "add_primitive" && operation_available(policy, id, Json::object(), "existing"))) {
            continue;
        }
        visible.push_back(std::move(entry));
    }
    return visible;
}

inline Commands::ToolRisk operation_risk(const std::string& id)
{
    if (id == "delete")
        return Commands::tool_risk("object_delete");
    if (id == "cut")
        return Commands::tool_risk("object_cut");
    if (id == "native_action")
        return Commands::tool_risk("action_run");
    if (id == "boolean" || id == "simplify")
        return {"critical", "Can remove geometry or part metadata. Recheck all affected parts before editing."};
    if (id == "open_editor")
        return {"high", "Runs outside the preview. Check the selection and native workflow before continuing."};
    if (id == "transform" || id == "drop_to_bed" || id == "duplicate" || id == "rename")
        return Commands::tool_risk("object_transform");
    return {"high", "Changes the live preview. Check the targets and review the cumulative result before applying."};
}

inline void annotate_operation(Json& item, const std::string& id)
{
    const auto risk    = operation_risk(id);
    item["sensitive"]  = risk.sensitive();
    item["risk_level"] = risk.level;
    item["risk"]       = risk.guidance();
}

inline Json model_tools(Plater& plater, const ToolPolicy& policy, bool external)
{
    auto result = ai_model_tools(plater);
    result["operations"] = visible_operations(policy, std::move(result.at("operations")));
    if (external)
        for (auto& entry : result.at("operations"))
            annotate_operation(entry, entry.at("operation").get_ref<const std::string&>());
    auto& editors = result.at("native_editors");
    editors.erase(std::remove_if(editors.begin(), editors.end(), [&](const Json& editor) {
        return !operation_available(policy, "open_editor", {{"editor", editor.at("editor")}});
    }), editors.end());
    return result;
}

inline Json describe(const Json& tools, const std::string& name, const Json& args, const ToolPolicy& policy, bool external)
{
    Json       results = Json::array();
    const auto key     = args.value("tool", "");
    for (const auto& t : tools) {
        const auto& id = t.at("name").get_ref<const std::string&>();
        if (!policy.allows(id))
            continue;
        const bool describe = name == "tool_describe" && key == id;
        if (describe || (name == "tool_list" && Commands::matches(id, args))) {
            Json item = describe ? t : Json{{"name", id}, {"read_only", t.at("annotations").at("readOnlyHint")}};
            if (external) {
                const auto& meta   = t.at("_meta");
                item["sensitive"]  = meta.at("com.snapmaker/sensitive");
                item["risk_level"] = meta.at("com.snapmaker/riskLevel");
                item["risk"]       = meta.at("com.snapmaker/risk");
            }
            if (describe)
                return item;
            results.push_back(std::move(item));
        }
    }
    for (const auto& entry : visible_operations(policy, AIPrintAssistant::model_tool_catalog())) {
        const auto id = entry.at("operation").get<std::string>();
        const bool describe = name == "tool_describe" && key == id;
        const bool action = name == "action_list" && id == "native_action";
        if (!describe && !action && !(name == "tool_list" && Commands::matches(id, args)))
            continue;
        Json item;
        if (action)
            item = {{"actions", entry.at("parameters").at("properties").at("action").at("enum")}, {"requires_interaction", !external}};
        else if (describe)
            item = {{"tool", "propose_model_operation"}, {"schema", entry}};
        else
            item = {{"operation", id}, {"tool", "propose_model_operation"}};
        if (external)
            annotate_operation(item, id);
        if (describe || action)
            return item;
        results.push_back(std::move(item));
    }
    if (name == "action_list")
        return {{"actions", Json::array()}, {"requires_interaction", !external}};
    if (name != "tool_list")
        throw std::runtime_error("Unknown tool or operation. Check tool_list.");
    return Commands::page(results, args);
}

inline Json settings(const AIPrintAssistant::Context& context, const std::string& name, const Json& args)
{
    const std::string scope = AIPrintAssistant::scope_name(context.scope);
    if (args.value("type", scope) != scope)
        throw std::runtime_error("Use request_edit_scope before reading a different settings scope.");
    Json                          entries = Json::array();
    std::set<std::string>         requested;
    std::map<std::string, size_t> categories;
    if (name == "settings_get")
        for (const auto& key : args.at("keys"))
            requested.insert(key.get<std::string>());
    for (const auto& setting : context.public_context.at("settings")) {
        const auto key      = setting.at("key").get<std::string>();
        const auto category = setting.value("category", "");
        ++categories[category];
        if (name == "settings_get") {
            if (requested.erase(key))
                entries.push_back(setting);
        } else if (name == "settings_list" && args.value("category", category) == category &&
                   Commands::matches(key + " " + setting.value("label", "") + " " + category, args))
            entries.push_back(setting);
    }
    if (!requested.empty())
        throw std::runtime_error("Some keys are unavailable in this scope. Check settings_list or get_print_context.");
    if (name == "settings_list_pages")
        for (const auto& [category, count] : categories)
            entries.push_back({{"category", category}, {"count", count}});
    Json result          = name == "settings_list" ? Commands::page(entries, args) : Json{{"items", entries}, {"total", entries.size()}};
    result["context_id"] = context.id;
    result["edit_scope"] = scope;
    result["object_id"]  = context.object_id.valid() ? std::to_string(context.object_id.id) : "";
    result["read_only"]  = context.read_only;
    return result;
}

inline Json presets(const std::string& name, const Json& args)
{
    auto&                   bundle     = *wxGetApp().preset_bundle;
    const auto              type       = name == "printer_list_models" ? std::string("printer") : args.value("type", "process");
    const PresetCollection& collection = type == "printer" ? bundle.printers : type == "filament" ? bundle.filaments : bundle.prints;
    Json                    items      = Json::array();
    for (const auto& p : collection.get_presets()) {
        if (p.is_default || !p.is_visible || !Commands::matches(p.name, args))
            continue;
        Json entry = {{"name", p.name}, {"compatible", p.is_compatible}, {"system", p.is_system}};
        if (type == "printer") {
            if (const auto* model = p.config.option<ConfigOptionString>("printer_model"))
                entry["model"] = model->value;
            if (const auto* nozzles = p.config.option<ConfigOptionFloats>("nozzle_diameter"))
                entry["nozzle_diameter"] = nozzles->values;
        }
        items.push_back(std::move(entry));
    }
    auto result        = Commands::page(items, args);
    result["selected"] = collection.get_edited_preset().name;
    result["type"]     = type;
    return result;
}

inline int plate_index(Plater& plater, const Json& args)
{
    auto&     plates = plater.get_partplate_list();
    const int index  = args.value("plate", plates.get_curr_plate_index());
    if (index < 0 || index >= plates.get_plate_count() || !plates.get_plate(index))
        throw std::runtime_error("Unknown plate. Inspect plate_list for current indices.");
    return index;
}

inline Json plate_data(Plater& plater, int index)
{
    auto& plates = plater.get_partplate_list();
    auto* plate  = plates.get_plate(index);
    int   w, d, h;
    plates.get_plate_size(w, d, h);
    const auto pos = plate->get_origin();
    const auto instances = plate->get_objects_on_this_plate();
    const std::set<const ModelObject*> objects(instances.begin(), instances.end());
    return {{"plate", index},
            {"name", plate->get_plate_name()},
            {"active", index == plates.get_curr_plate_index()},
            {"locked", plate->is_locked()},
            {"object_count", objects.size()},
            {"instance_count", instances.size()},
            {"origin", {pos.x(), pos.y(), pos.z()}},
            {"size", {w, d, h}},
            {"slice_valid", plate->is_slice_result_valid()},
            {"bed_type", int(plate->get_bed_type())},
            {"effective_bed_type", int(plate->get_bed_type(true))},
            {"effective_print_sequence", int(plate->get_real_print_seq())},
            {"print_sequence", int(plate->get_print_seq())}};
}

inline Json plates(Plater& plater)
{
    auto& list  = plater.get_partplate_list();
    Json  items = Json::array();
    for (int i = 0; i < list.get_plate_count(); ++i)
        items.push_back(plate_data(plater, i));
    return {{"plates", items}, {"active", list.get_curr_plate_index()}, {"total", items.size()}};
}

inline bool ready(Plater& plater)
{
    return !plater.is_loading_project() && !plater.is_background_process_slicing() && !plater.is_export_gcode_scheduled() &&
           plater.get_ui_job_worker().is_idle();
}

inline Json state(Plater& plater)
{
    const auto& bundle = *wxGetApp().preset_bundle;
    return {{"ready", ready(plater)},
            {"tab", plater.is_view3D_shown()  ? "prepare" :
                    plater.is_preview_shown() ? "preview" :
                                                "other"},
            {"plate_count", plater.get_partplate_list().get_plate_count()},
            {"objects", plater.model().objects.size()},
            {"selection", plater.get_selection().get_content()},
            {"dirty", plater.is_project_dirty()},
            {"can_undo", plater.can_undo()},
            {"can_redo", plater.can_redo()},
            {"printer", bundle.printers.get_edited_preset().name},
            {"process", bundle.prints.get_edited_preset().name},
            {"filament", bundle.filaments.get_edited_preset().name}};
}

inline Json center(Plater& plater, const Json& args)
{
    const auto context = ai_model_context(plater);
    if (args.contains("context_id") && args.at("context_id")!=context.id)
        throw std::runtime_error("Stale selection. Read object_list again.");
    const auto& objects = plater.model().objects;
    int oi = mcp_model::resolve(objects,args,"object");
    if (oi<0)
        throw std::runtime_error("Choose object or object_id.");
    const auto& obj = *objects[oi];
    int ii = mcp_model::resolve(obj.instances,args,"instance",obj.instances.size()==1?0:-1);
    if (ii<0)
        throw std::runtime_error("Specify the instance to center.");
    auto& list = plater.get_partplate_list();
    const int pi = list.find_instance(oi,ii);
    if (pi<0 || pi>=list.get_plate_count() || list.is_locked(pi))
        throw std::runtime_error("Select an instance on an unlocked plate.");
    const auto destination = list.get_plate(pi)->get_center_origin();
    const auto origin = obj.instance_bounding_box(size_t(ii)).center();
    Json params = {{"mode","move"},{"value",{destination.x()-origin.x(),destination.y()-origin.y(),0.0}},
                   {"instance_id",std::to_string(obj.instances[ii]->id().id)},{"drop_to_bed",false}};
    return {{"context_id",context.id},{"operation","transform"},{"object_id",std::to_string(obj.id().id)},
            {"volume_id",""},{"parameters",std::move(params)}};
}

inline void require_closed_editor(Plater& plater)
{
    auto* canvas = plater.canvas3D();
    if (!canvas || canvas->is_layers_editing_enabled() || canvas->get_gizmos_manager().get_current_type() != GLGizmosManager::Undefined)
        throw std::runtime_error("Finish or close the current model editor first.");
}

inline Json select_object(Plater& plater, const Json& args)
{
    require_closed_editor(plater);
    if (args.contains("objects")) {
        if (args.size() != 1 + args.count("context_id") ||
            (args.contains("context_id") && args.at("context_id")!=ai_model_context(plater).id))
            throw std::runtime_error("Use objects with an optional current context_id only.");
        const auto& objects = plater.model().objects;
        std::set<unsigned> selected;
        for (const auto& value : args.at("objects")) {
            const unsigned i = value.get<unsigned>();
            if (i>=objects.size() || !selected.insert(i).second || objects[i]->instances.empty())
                throw std::runtime_error("Choose distinct existing objects.");
        }
        auto& selection = plater.canvas3D()->get_selection();
        for (unsigned index : selected)
            selection.add_object(index,index==*selected.begin());
        wxGetApp().obj_list()->update_selections();
        if (selection.get_content().size() != selected.size() ||
            !std::all_of(selected.begin(), selected.end(), [&](unsigned i) { return selection.get_content().count(i); }))
            throw std::runtime_error("Not all objects could be selected. Recheck object_list.");
        return {{"objects",selected},{"context_id",ai_model_context(plater).id}};
    }
    if (!args.contains("object") && !args.contains("object_id"))
        throw std::runtime_error("Supply object or object_id.");
    if (args.contains("context_id") && args.at("context_id") != ai_model_context(plater).id)
        throw std::runtime_error("Stale selection. Read object_list again.");
    const auto& objects  = plater.model().objects;
    int         oi       = mcp_model::resolve(objects, args, "object");
    const auto& object   = *objects[oi];
    bool        instance = args.contains("instance") || args.contains("instance_id");
    bool        part     = args.contains("part") || args.contains("part_id");
    if (part && !instance && object.instances.size() != 1)
        throw std::runtime_error("Choose an instance for this part.");
    int ii = mcp_model::resolve(object.instances, args, "instance", 0);
    if (object.instances.empty())
        throw std::runtime_error("Object has no instances.");
    const int vi        = part ? mcp_model::resolve(object.volumes, args, "part") : -1;
    auto&     selection = plater.canvas3D()->get_selection();
    if (part)
        selection.add_volume(oi, vi, ii);
    else if (instance)
        selection.add_instance(oi, ii);
    else
        selection.add_object(oi);
    wxGetApp().obj_list()->update_selections();
    if (selection.get_content().size() != 1 || !selection.get_content().count(oi))
        throw std::runtime_error("Object unavailable for selection.");
    return {{"object", oi}, {"object_id", std::to_string(object.id().id)}, {"context_id", ai_model_context(plater).id}};
}

inline std::string plate_view(Plater& plater, int dim, wxImage* preview)
{
    auto* canvas = plater.get_view3D_canvas3D();
    if (!canvas || !plater.is_view3D_shown())
        throw std::runtime_error("Open Prepare before requesting a plate view.");
    auto& plates = plater.get_partplate_list();
    auto* plate  = plates.get_curr_plate();
    if (!plate || !plate->has_printable_instances())
        throw std::runtime_error("The active plate has no printable objects inside the build area. Check plate_list or object_list.");
    if (!canvas->is_initialized() || !canvas->make_current_for_postinit())
        throw std::runtime_error("Wait for the Prepare view to finish loading before requesting a plate view.");

    ThumbnailData          thumbnail;
    const ThumbnailsParams params{{}, true, true, false, true, plates.get_curr_plate_index()};
    canvas->render_thumbnail(thumbnail, dim, dim, params, Camera::EType::Ortho);
    if (!thumbnail.is_valid() || thumbnail.width != unsigned(dim) || thumbnail.height != unsigned(dim))
        throw std::runtime_error("Unable to render a build plate image.");
    wxImage image(dim, dim, false);
    if (!image.IsOk() || !AIPrintAssistant::plate_view_rgb(thumbnail.pixels, dim, image.GetData()))
        throw std::runtime_error("The plate render was blank. Check that the printable objects are visible in Prepare.");
    wxMemoryOutputStream stream;
    if (!image.SaveFile(stream, wxBITMAP_TYPE_PNG) || stream.GetSize() > 4 * 1024 * 1024)
        throw std::runtime_error("Unable to encode a plate view.");
    std::vector<unsigned char> png(stream.GetSize());
    stream.CopyTo(png.data(), png.size());
    if (preview)
        *preview = image;
    return wxBase64Encode(png.data(), png.size()).ToStdString();
}

inline Json preferences(const Json& args)
{
    Json values = {{"language", wxGetApp().app_config->get("language")},
                   {"user_mode", wxGetApp().get_mode_str()},
                   {"show_hints", wxGetApp().app_config->get_bool("show_hints")},
                   {"show_splash_screen", wxGetApp().app_config->get_bool("show_splash_screen")}};
    if (!args.contains("keys"))
        return values;
    Json selected = Json::object();
    for (const auto& k : args.at("keys")) {
        const auto key = k.get<std::string>();
        selected[key]  = values.at(key);
    }
    return selected;
}

inline Json window_state()
{
    auto*      frame = wxGetApp().mainframe;
    const auto size  = frame->GetSize();
    return {{"window", "main"},
            {"maximized", frame->IsMaximized()},
            {"minimized", frame->IsIconized()},
            {"active", frame->IsActive()},
            {"size", {size.x, size.y}}};
}

inline Json view(Plater& plater, const std::string& name, const Json& args)
{
    if (args.empty())
        throw std::runtime_error("Supply a view or window setting.");
    if (name == "window_set") {
        auto*      frame = wxGetApp().mainframe;
        const auto state = args.value("state", "");
        if (state == "minimized")
            frame->Iconize(true);
        if (state == "normal" || state == "maximized") {
            frame->Iconize(false);
            frame->Maximize(state == "maximized");
        }
        if (args.value("raise", false))
            frame->Raise();
        return window_state();
    }
    const auto tab = args.value("tab", "");
    if (tab == "preview" && !plater.get_partplate_list().get_curr_plate()->is_slice_result_valid())
        throw std::runtime_error("Slice the active plate before opening Preview.");
    if (!tab.empty())
        plater.select_view_3D(tab == "prepare" ? "3D" : "Preview", true);
    if (args.contains("direction"))
        plater.select_view(args.at("direction").get<std::string>());
    return {{"tab", plater.is_preview_shown() ? "preview" : "prepare"}, {"requested", args}};
}

// These actions affect the native project or open a user-owned dialog. Never
// accept client paths, program text or automatic answers. Recheck after consent.
inline Json apply_native(Plater& plater, const std::string& name, const Json& args)
{
    if (!ready(plater))
        throw std::runtime_error("Wait for the current operation to finish.");
    if (args.contains("context_id") && args.at("context_id")!=ai_model_context(plater).id)
        throw std::runtime_error("The project or selection changed. Read object_list again.");
    require_closed_editor(plater);
    if (name=="object_set_printable") {
        const auto& objects = plater.model().objects;
        const int oi = mcp_model::resolve(objects,args,"object");
        if (oi<0 || objects[oi]->instances.size()!=1)
            throw std::runtime_error("Choose a single-instance object.");
        const bool requested = args.at("printable").get<bool>();
        if (objects[oi]->instances[0]->printable!=requested) {
            select_object(plater,{{"object",oi}});
            wxGetApp().obj_list()->toggle_printable_state();
            if (objects[oi]->instances[0]->printable!=requested)
                throw std::runtime_error("The native printable toggle was unavailable.");
        }
        return {{"object",oi},{"printable",requested}};
    }
    if (name=="object_reload_from_disk" || name=="part_replace") {
        if (plater.get_selection().is_wipe_tower())
            throw std::runtime_error("Select a model part first.");
        if (name=="object_reload_from_disk" && plater.can_reload_from_disk())
            plater.reload_from_disk();
        else if (name=="part_replace" && plater.can_replace_with_stl())
            plater.replace_with_stl();
        else
            throw std::runtime_error("File operation unavailable for the current selection.");
        return {{"status","handed_to_user"},{"action",name}};
    }
    if (name=="plate_set_settings") {
        const int pi=plate_index(plater,args);
        if (pi!=plater.get_partplate_list().get_curr_plate_index())
            throw std::runtime_error("Select that plate first.");
        wxCommandEvent event;
        event.SetInt(pi);
        plater.open_platesettings_dialog(event);
        return plate_data(plater,pi);
    }
    if (name=="preferences_set") {
        const auto& values = args.at("values");
        if (values.empty())
            throw std::runtime_error("Specify a preference.");
        for (const char* key : {"show_hints","show_splash_screen"})
            if (values.contains(key))
                wxGetApp().app_config->set_bool(key,values.at(key).get<bool>());
        return preferences(Json::object());
    }
    if (name == "settings_set_mode") {
        wxGetApp().save_mode(args.at("mode") == "advanced" ? comAdvanced : comSimple);
        return {{"mode", wxGetApp().get_mode_str()}};
    }
    if (name == "filament_add" || name == "filament_delete") {
        const auto&  presets = wxGetApp().preset_bundle->filament_presets;
        const size_t count   = presets.size();
        if (name == "filament_add")
            plater.sidebar().add_filament();
        else {
            const size_t slot = args.at("filament_slot").get<size_t>();
            if (count <= 1 || slot == 0 || slot > count)
                throw std::runtime_error("Choose an existing physical filament slot. One slot must remain.");
            plater.sidebar().delete_filament(slot - 1);
        }
        if (count == presets.size())
            throw std::runtime_error("Filament count unchanged. The action was declined or a limit was reached.");
        return {{"physical_slots", presets.size()}};
    }
    if (name == "preset_select") {
        auto*       tab     = wxGetApp().get_tab(Preset::TYPE_PRINT);
        const auto& presets = wxGetApp().preset_bundle->prints;
        const auto  label   = args.at("name").get<std::string>();
        const auto* preset  = presets.find_preset(label, false);
        if (!tab || !preset || !preset->is_visible || !preset->is_compatible || preset->is_default)
            throw std::runtime_error("Select a visible compatible process from preset_list.");
        if (presets.get_edited_preset().name != label && !tab->select_preset(label))
            throw std::runtime_error("Preset change cancelled or unavailable.");
        return {{"selected", presets.get_edited_preset().name}};
    }
    if (name == "window_open" || name == "preset_import" || name == "preset_export" || name == "preset_save") {
        if (name == "preset_import")
            wxGetApp().import_presets();
        else if (name == "preset_save") {
            auto* tab = wxGetApp().get_tab(args.at("type") == "process" ? Preset::TYPE_PRINT : Preset::TYPE_FILAMENT);
            if (!tab)
                throw std::runtime_error("No active preset.");
            tab->save_preset();
        } else if (name == "window_open" && args.at("window") == "preferences")
            wxGetApp().open_preferences();
        else
            wxGetApp().mainframe->export_config();
        return {{"status", "handed_to_user"}, {"action", name}};
    }
    if (name == "undo" || name == "redo") {
        if (name == "undo" ? !plater.can_undo() : !plater.can_redo())
            throw std::runtime_error("No available step in that direction.");
        if (name == "undo")
            plater.undo();
        else
            plater.redo();
        return {{"status", "dispatched"}, {"action", name}};
    }
    if (name.compare(0, 8, "project_") == 0) {
        if (name == "project_new")
            plater.new_project();
        else if (name == "project_open")
            plater.load_project();
        else if (name == "project_import" && plater.can_add_model())
            plater.add_model();
        else if (name == "project_save")
            return {{"status", plater.save_project(true) == wxID_YES ? "saved" : "cancelled"}};
        else if (name == "project_export" && !plater.model().objects.empty())
            plater.export_stl();
        else
            throw std::runtime_error("This file action is not available in the current workspace.");
        return {{"status", "handed_to_user"}, {"action", name}, {"verify", "Read app_state and object_list for the outcome."}};
    }
    auto& list  = plater.get_partplate_list();
    int   index = plate_index(plater, args);
    auto* plate = list.get_plate(index);
    if (name == "plate_add" || name == "plate_duplicate") {
        if (!plater.can_add_plate())
            throw std::runtime_error("No space for another plate.");
        plater.take_snapshot(name);
        index = name == "plate_add" ? list.create_plate() : plater.duplicate_plate(index);
        if (index < 0 || plater.select_plate(index) != 0)
            throw std::runtime_error("Could not activate the new plate. Inspect plate_list.");
        plater.update();
    } else if (name == "plate_delete") {
        if (!plater.can_delete_plate() || plate->is_locked() || plater.delete_plate(index) != 0)
            throw std::runtime_error("Cannot remove the only plate or a locked plate.");
        return plates(plater);
    } else if (name == "plate_lock") {
        const bool locked = args.at("locked").get<bool>();
        if (locked != plate->is_locked()) {
            plater.take_snapshot(name);
            if (list.lock_plate(index, locked) != 0)
                throw std::runtime_error("Could not change the plate lock.");
        }
    } else if (name == "plate_rename") {
        const auto title = args.at("name").get<std::string>();
        if (title.empty() || title.size() > 128 || std::any_of(title.begin(), title.end(), [](unsigned char c) { return c < 32; }))
            throw std::runtime_error("Expected a plate name of 1–128 bytes.");
        plater.take_snapshot(name);
        plate->set_plate_name(title);
        wxGetApp().obj_list()->reload_all_plates();
    } else if (name == "plate_select") {
        if (plater.select_plate(index) != 0)
            throw std::runtime_error("Could not activate the specified plate.");
    } else
        throw std::runtime_error("Unsupported workspace operation.");
    plater.canvas3D()->set_as_dirty();
    return plate_data(plater, index);
}
} // namespace Slic3r::GUI::mcp_workspace
