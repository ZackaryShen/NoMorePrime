#include "AIPrintRisks.hpp"
#include "Model.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Slic3r::AIPrintAssistant {
using json = nlohmann::json;

bool avoid_loop_wipe(const Vec3d& size, double printable_height)
{
    const double width = std::min(size.x(), size.y());
    return printable_height > 0. && size.z() >= TALL_SHARE * printable_height - EPSILON && width > 0. &&
           size.z() > SLENDER_HEIGHTS * width;
}

void check_loop_wipe(const ModelObject& object, double printable_height)
{
    for (const auto* instance : object.instances) {
        if (!instance->printable)
            continue;
        const auto bounds = object.instance_convex_hull_bounding_box(instance);
        if (bounds.defined && avoid_loop_wipe(bounds.size(), printable_height))
            throw std::runtime_error("Leave Wipe on loops (wipe_on_loops) off for " + object.name +
                                     ". An inward wipe near the top of a tall, narrow part risks nozzle contact. "
                                     "Retry any other changes without this setting.");
    }
}

void read_support_state(RiskInputs& inputs, const ModelObject& object, const DynamicPrintConfig& settings)
{
    inputs.supports_on = settings.opt_bool("enable_support");
    inputs.automatic_support_type.clear();
    const auto* type = settings.option<ConfigOptionEnum<SupportType>>("support_type");
    if (!type || is_auto(type->value) || (settings.has("enforce_support_layers") && settings.opt_int("enforce_support_layers") > 0))
        return;
    // Match Print's enforcer test. Blocker-only painting does not create supports.
    for (const auto* volume : object.volumes)
        if (volume->is_support_enforcer() ||
            (volume->is_model_part() && volume->supported_facets.has_facets(*volume, EnforcerBlockerType::ENFORCER)))
            return;
    inputs.automatic_support_type = is_tree(type->value) ? "tree(auto)" : "normal(auto)";
}

std::vector<PrintRisk> print_risks(const FeatureReport* report, const RiskInputs& inputs)
{
    std::vector<PrintRisk> risks;
    if (inputs.printable_height > 0. && inputs.object_height >= TALL_SHARE * inputs.printable_height - EPSILON) {
        PrintRisk risk;
        risk.code       = "too_tall";
        risk.value      = inputs.object_height;
        risk.limit      = inputs.printable_height;
        risk.avoid_wipe = inputs.avoid_wipe;
        risks.push_back(std::move(risk));
    }
    if (report == nullptr)
        return risks;
    const auto advice = feature_advice(*report);
    const bool active = inputs.supports_on && inputs.automatic_support_type.empty();
    if (advice.supports_needed && !active) {
        PrintRisk risk;
        risk.code    = "supports_needed";
        risk.automatic_support_type = inputs.automatic_support_type;
        risk.supports_on            = inputs.supports_on;
        risk.fixable = true;
        for (const auto& reason : advice.because) {
            // A calibration print can intentionally test bridges and overhangs. A file name alone
            // must never hide an island that has no material under its first layer.
            if (advice.test_piece && reason.reason != "starts_in_mid_air")
                continue;
            ++risk.count;
            if (risk.features.size() < MAX_RISK_FEATURES)
                risk.features.push_back(reason.feature);
            ++(reason.reason == "starts_in_mid_air" ? risk.floating : reason.reason == "bridge_longer_than_mm" ? risk.bridges : risk.overhangs);
        }
        if (risk.count > 0)
            risks.push_back(std::move(risk));
    }
    if (active && !inputs.open_cavities.empty()) {
        PrintRisk risk;
        risk.code    = "supports_in_cavity";
        risk.fixable = true;
        risk.count   = inputs.open_cavities.size();
        risk.features.assign(inputs.open_cavities.begin(),
                             inputs.open_cavities.begin() + std::min(inputs.open_cavities.size(), MAX_RISK_FEATURES));
        risks.push_back(std::move(risk));
    }
    return risks;
}

json print_risks_json(const std::vector<PrintRisk>& risks)
{
    auto tenth = [](double value) { return std::round(value * 10.) / 10.; };
    json list  = json::array();
    for (const auto& risk : risks) {
        json item = {{"code", risk.code}};
        if (risk.code == "too_tall") {
            item["height_mm"]           = tenth(risk.value);
            item["printable_height_mm"] = tenth(risk.limit);
            item["meaning"] = risk.value > risk.limit ? "Taller than the printer can print." :
                                                        "Within a fifth of the tallest the printer can print: tall prints wobble and "
                                                        "come loose more easily, and nothing may be added on top.";
            if (risk.avoid_wipe)
                item["avoid_enabling"] = "wipe_on_loops";
            if (risk.value <= risk.limit)
                item["check"] = "Check that the space below the bed is clear and the first layer sticks well.";
        } else {
            item["features"] = risk.features;
            item["count"]    = risk.count;
            if (risk.code == "supports_needed") {
                item["starts_in_mid_air"] = risk.floating;
                item["overhangs"]         = risk.overhangs;
                item["long_bridges"]      = risk.bridges;
                if (!risk.automatic_support_type.empty()) {
                    item["meaning"] = "Manual supports have no enforcers. Offer automatic supports or let the user paint supports.";
                    item["fix"] = "automatic_supports";
                    item["enable_support"] = risk.supports_on;
                    item["suggested_support_type"] = risk.automatic_support_type;
                } else {
                    item["meaning"] = "Supports are off and these features need them.";
                    item["fix"]     = "enable_support";
                }
            } else {
                item["meaning"] = "Supports are on and would grow inside these closed cavities, where they cannot be taken out.";
                item["fix"]     = "support_blockers";
            }
        }
        list.push_back(std::move(item));
    }
    return list;
}

std::vector<std::string> open_cavities(const FeatureReport& report, const ModelObject& object, size_t instance)
{
    std::vector<BoundingBoxf3> blockers;
    if (instance < object.instances.size()) {
        const Transform3d placed = object.instances[instance]->get_matrix();
        for (const auto* volume : object.volumes)
            if (volume->type() == ModelVolumeType::SUPPORT_BLOCKER)
                blockers.push_back(volume->mesh().transformed_bounding_box(placed * volume->get_matrix()));
    }
    std::vector<std::string> open;
    for (const auto& feature : report.features) {
        if (feature.kind != "cavity" || !feature.box.defined)
            continue;
        // A blocker made for a cavity is the air inside it; one that holds most of the cavity's box covers it.
        const Vec3d  size   = feature.box.size();
        const double volume = std::max(size.x() * size.y() * size.z(), EPSILON);
        const bool   covered = std::any_of(blockers.begin(), blockers.end(), [&](const BoundingBoxf3& blocker) {
            double shared = 1.;
            for (int axis = 0; axis < 3; ++axis)
                shared *= std::max(0., std::min(feature.box.max(axis), blocker.max(axis)) - std::max(feature.box.min(axis), blocker.min(axis)));
            return shared >= 0.5 * volume;
        });
        if (!covered)
            open.push_back(feature.id);
    }
    return open;
}

} // namespace Slic3r::AIPrintAssistant
