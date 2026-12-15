#pragma once

#include "Point.hpp"
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace Slic3r {
class TriangleMesh;

namespace AIPrintAssistant {

inline constexpr size_t MAX_DESIGN_FEATURES = 8;

struct DesignHole
{
    Vec3d                 center_mm = Vec3d::Zero();
    char                  axis = 'z';
    double                diameter_mm = 0.;
    double                nominal_mm = 0.; // Optional nominal screw size, distinct from the opening.
    std::optional<double> tolerance_mm;
    bool                  paired = false; // Common pin through two separated walls.
};

// Measurements in program coordinates. A pocket opens on the specified end of
// the part. A gap uses a free point or a uniquely identifiable horizontal seat.
struct DesignFeature
{
    std::string           kind; // cylinder, bore, pocket, gap, steps, shaft, window, slot or clip
    char                  axis = 'z';
    std::optional<Vec3d>  center_mm;
    double                diameter_mm = 0.;
    double                depth_mm = 0.;
    double                width_mm = 0.;
    double                length_mm = 0.; // Zero spans the full outside cylinder.
    std::string           side = "max";
    char                  up = 'z';
    std::optional<double> tolerance_mm;
    char                  along = 'x'; // Window/slot length, or direction of clip opening.
    double                wall_mm = 0.; // Optional wall on either side of the cable.
    std::vector<double>   lengths_mm;  // Bands ordered from the minimum of axis.
    std::vector<double>   heights_mm;  // Step heights above the base.
    std::vector<double>   diameters_mm; // Outside shaft diameters.
    bool                  paired = false; // Bore only.
};

struct DesignPartSpec
{
    std::string             part;
    Vec3d                   size_mm = Vec3d::Zero(); // Zero leaves that axis unconstrained.
    double                  tolerance_mm = 0.2;
    size_t                  solids = 1;
    std::vector<DesignHole> holes;
    std::vector<DesignFeature> features;
    Vec3d                   body_size_mm = Vec3d::Zero(); // Dominant flat faces, excluding applied relief.
};

struct DesignCheck
{
    bool           passed = false;
    int            score = 0; // 100 meets all declared checks, 0 means the geometry could not be checked.
    nlohmann::json report;
};

nlohmann::json design_part_schema();
DesignPartSpec parse_design_part_spec(const nlohmann::json& value);

// Run on the original mesh in program coordinates before rotation, centring or
// placement. No model objects, IDs or slicer state are needed on the worker.
// Checks mesh connectivity and edge incidence, not arbitrary self-intersections.
DesignCheck check_design_part(const TriangleMesh& mesh, const DesignPartSpec& spec);

// Independent checks on user-requested features. The second check infers
// the seated pose of a pair of shells and therefore provides advice only.
nlohmann::json check_through_openings(const TriangleMesh& mesh, char axis, const nlohmann::json& target);
nlohmann::json sample_wall_clearance(const TriangleMesh& body, const TriangleMesh& lid, double gap);

struct DesignPlacement
{
    std::string part;
    Vec3d       translate_mm = Vec3d::Zero();
    Vec3d       rotate_deg = Vec3d::Zero();
};

struct DesignPair
{
    std::string          a, b;
    double               min_clearance_mm = 0.;
    std::optional<Vec3d> insert_from_mm; // Offset of a from its final pose, in world coordinates.
    size_t               samples = 8;
    bool                 allow_engagement = false;
};

struct DesignAssemblySpec
{
    std::vector<DesignPlacement> placements;
    std::vector<DesignPair>      pairs;
};

nlohmann::json design_assembly_schema();
DesignAssemblySpec parse_design_assembly_spec(const nlohmann::json& value);
std::map<std::string, Transform3d> design_assembly_poses(const DesignAssemblySpec& spec);
DesignCheck check_design_assembly(const std::map<std::string, const TriangleMesh*>& parts, const DesignAssemblySpec& spec);

} // namespace AIPrintAssistant
} // namespace Slic3r
