#pragma once

#include "AIModelFeatures.hpp"
#include <string>
#include <vector>

namespace Slic3r {
class ModelObject;

namespace AIPrintAssistant {

// An object that reaches this share of the height the printer can print gets a warning before slicing.
inline constexpr double TALL_SHARE = 0.8;
// Same stance test as generated-model orientation. Measure the narrower horizontal extent in the print pose.
inline constexpr double SLENDER_HEIGHTS = 4.;
bool avoid_loop_wipe(const Vec3d& size, double printable_height);
// Only for a proposed change that would turn Wipe on loops on. Existing settings remain untouched.
void check_loop_wipe(const ModelObject& object, double printable_height);

// What the application knows about an object besides its features.
struct RiskInputs
{
    double                   object_height    = 0.;    // its top above the plate, mm
    double                   printable_height = 0.;    // the printer's, mm; 0 when it is not known
    bool                     avoid_wipe = false;
    bool                     supports_on      = false; // enable_support as the object prints now
    std::vector<std::string> open_cavities;            // cavities of the report that no support blocker covers
    // Automatic counterpart of an empty manual setup. Empty if no mode change is needed.
    std::string              automatic_support_type;
};

// Read the effective settings and manual enforcers without changing the user's support choices.
void read_support_state(RiskInputs& inputs, const ModelObject& object, const DynamicPrintConfig& settings);

// Something the fixed rules find wrong with an object as it would print now. The rules need no model and
// give the same answer every time, so the application can warn about it and offer the fix itself.
struct PrintRisk
{
    std::string              code;      // too_tall, supports_needed or supports_in_cavity
    std::vector<std::string> features;  // what it is about, as many as MAX_RISK_FEATURES
    size_t                   count = 0; // how many there are in all
    // supports_needed: its reasons by kind.
    size_t floating = 0, overhangs = 0, bridges = 0;
    std::string automatic_support_type;
    bool        supports_on = false;
    // too_tall: the object's height and the printer's, mm.
    double value = 0., limit = 0.;
    bool   avoid_wipe = false;
    // The application can take the risk away itself: supports on, or blockers in the cavities.
    bool fixable = false;
};
inline constexpr size_t MAX_RISK_FEATURES = 8;

// The risks of an object. Without a report only its height is judged.
std::vector<PrintRisk> print_risks(const FeatureReport* report, const RiskInputs& inputs);
// For the assistant: each risk with its code, what it counted and the fix the application offers.
nlohmann::json print_risks_json(const std::vector<PrintRisk>& risks);

// The report's enclosed cavities that no support blocker of the object covers, largest first. Supports
// that grow inside one cannot be taken out.
std::vector<std::string> open_cavities(const FeatureReport& report, const ModelObject& object, size_t instance);

} // namespace AIPrintAssistant
} // namespace Slic3r
