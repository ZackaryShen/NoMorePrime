#include "AIDesignChecks.hpp"
#include "TriangleMesh.hpp"
#include "ExPolygon.hpp"
#include "TriangleMeshSlicer.hpp"
#include "ClipperUtils.hpp"
#include "MinAreaBoundingBox.hpp"
#include "AABBTreeIndirect.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace Slic3r::AIPrintAssistant {
namespace {
using json = nlohmann::json;

constexpr size_t MAX_HOLES = 16;
constexpr size_t MAX_BANDS = 12;
constexpr size_t MAX_ISSUES = 8;
constexpr size_t MAX_FACES = 1000000;
constexpr double MAX_MM = 2000.;
constexpr double MAX_POSITION = 1000000.;

void fields(const json& value, const std::string& path, std::initializer_list<std::string> names)
{
    if (!value.is_object())
        throw std::runtime_error(path + " must be an object.");
    for (auto it = value.begin(); it != value.end(); ++it)
        if (std::find(names.begin(), names.end(), it.key()) == names.end())
            throw std::runtime_error(path + " has an unknown field: " + it.key().substr(0, 40));
}

double number(const json& value, const std::string& path, double lo, double hi)
{
    if (value.is_number()) {
        const double n = value.get<double>();
        if (std::isfinite(n) && n >= lo && n <= hi)
            return n;
    }
    throw std::runtime_error(path + " must be a finite number in [" + json(lo).dump() + ", " + json(hi).dump() + "].");
}

Vec3d triple(const json& value, const std::string& path, double lo, double hi)
{
    if (!value.is_array() || value.size() != 3)
        throw std::runtime_error(path + " must contain three numbers in XYZ order.");
    Vec3d v;
    for (size_t i = 0; i < 3; ++i)
        v[i] = number(value[i], path + "[" + std::to_string(i) + "]", lo, hi);
    return v;
}

json xyz(const Vec3d& p) { return json::array({p.x(), p.y(), p.z()}); }

DesignFeature parse_feature(const json& f, const std::string& path)
{
    if (!f.is_object() || !f.contains("kind") || !f.at("kind").is_string())
        throw std::runtime_error(path + " requires a feature kind.");
    auto axis = [&](const char* key) {
        if (!f.contains(key) || (f.at(key) != "x" && f.at(key) != "y" && f.at(key) != "z"))
            throw std::runtime_error(path + "." + key + " must be x, y or z.");
        return f.at(key).get<std::string>()[0];
    };
    auto positive = [&](const char* key) {
        const double n = f.contains(key) ? number(f.at(key), path + "." + key, 0., MAX_MM) : 0.;
        if (n <= 0.)
            throw std::runtime_error(path + "." + key + " must be positive.");
        return n;
    };
    auto bands = [&](const char* key) {
        if (!f.contains(key) || !f.at(key).is_array() || f.at(key).size() < 2 || f.at(key).size() > MAX_BANDS)
            throw std::runtime_error(path + "." + key + " requires 2 to 12 positive measurements.");
        std::vector<double> out;
        for (const auto& field : f.at(key)) {
            const double n = number(field, path + "." + key, 0., MAX_MM);
            if (n <= 0.)
                throw std::runtime_error(path + "." + key + " must contain positive measurements.");
            out.push_back(n);
        }
        return out;
    };
    DesignFeature feature;
    feature.kind = f.at("kind").get<std::string>();
    feature.axis = axis("axis");
    if (f.contains("center_mm"))
        feature.center_mm = triple(f.at("center_mm"), path + ".center_mm", -MAX_POSITION, MAX_POSITION);
    if (f.contains("tolerance_mm"))
        feature.tolerance_mm = number(f.at("tolerance_mm"), path + ".tolerance_mm", 0., 10.);
    if (feature.kind == "bore") {
        fields(f, path, {"kind", "axis", "center_mm", "diameter_mm", "tolerance_mm", "paired"});
        if (f.contains("paired") && !f.at("paired").is_boolean())
            throw std::runtime_error(path + ".paired must be a boolean.");
        feature.paired = f.value("paired", false);
        feature.diameter_mm = positive("diameter_mm");
    } else if (feature.kind == "cylinder") {
        fields(f, path, {"kind", "axis", "center_mm", "diameter_mm", "length_mm", "tolerance_mm"});
        feature.diameter_mm = positive("diameter_mm");
        if (f.contains("length_mm"))
            feature.length_mm = positive("length_mm");
    } else if (feature.kind == "pocket" || feature.kind == "window" || feature.kind == "slot") {
        if (feature.kind == "pocket") {
            fields(f, path, {"kind", "axis", "center_mm", "diameter_mm", "depth_mm", "side", "tolerance_mm"});
            feature.diameter_mm = positive("diameter_mm");
            feature.depth_mm = positive("depth_mm");
        } else {
            fields(f, path, {"kind", "axis", "along", "center_mm", "length_mm", "width_mm", "depth_mm", "side", "tolerance_mm"});
            feature.along = axis("along");
            feature.length_mm = positive("length_mm");
            feature.width_mm = positive("width_mm");
            if (feature.axis == feature.along || (feature.kind == "slot" && feature.length_mm <= feature.width_mm))
                throw std::runtime_error(path + " requires distinct axes and a rounded slot must be longer than its width.");
            if (f.contains("depth_mm"))
                feature.depth_mm = positive("depth_mm");
            else if (f.contains("side"))
                throw std::runtime_error(path + ".side only applies to blind cuts with depth_mm.");
        }
        if (f.contains("side")) {
            if (f.at("side") != "min" && f.at("side") != "max")
                throw std::runtime_error(path + ".side must be min or max.");
            feature.side = f.at("side").get<std::string>();
        }
    } else if (feature.kind == "clip") {
        fields(f, path, {"kind", "axis", "along", "diameter_mm", "width_mm", "wall_mm", "center_mm", "tolerance_mm"});
        feature.along       = axis("along");
        feature.diameter_mm = positive("diameter_mm");
        feature.width_mm    = positive("width_mm");
        if (f.contains("wall_mm"))
            feature.wall_mm = positive("wall_mm");
        if (feature.axis == feature.along || feature.width_mm >= feature.diameter_mm)
            throw std::runtime_error(path + " needs a transverse opening narrower than the cable.");
    } else if (feature.kind == "gap") {
        fields(f, path, {"kind", "axis", "center_mm", "width_mm", "up", "tolerance_mm"});
        feature.width_mm = positive("width_mm");
        if (f.contains("up"))
            feature.up = axis("up");
        if (!feature.center_mm && feature.up == feature.axis)
            throw std::runtime_error(path + " needs a distinct up axis for automatic seat detection.");
    } else if (feature.kind == "steps" || feature.kind == "shaft") {
        const bool steps = feature.kind == "steps";
        feature.lengths_mm = bands("lengths_mm");
        if (steps) {
            fields(f, path, {"kind", "axis", "up", "lengths_mm", "heights_mm", "tolerance_mm"});
            feature.heights_mm = bands("heights_mm");
            if (f.contains("up"))
                feature.up = axis("up");
            if (feature.up == feature.axis)
                throw std::runtime_error(path + " requires distinct step and up axes.");
        } else {
            fields(f, path, {"kind", "axis", "lengths_mm", "diameters_mm", "tolerance_mm"});
            feature.diameters_mm = bands("diameters_mm");
        }
        const auto& values = steps ? feature.heights_mm : feature.diameters_mm;
        if (values.size() != feature.lengths_mm.size() || std::accumulate(feature.lengths_mm.begin(), feature.lengths_mm.end(), 0.) > MAX_MM)
            throw std::runtime_error(path + " needs one value per band, with total length at most 2000 mm.");
        if (std::adjacent_find(values.begin(), values.end()) != values.end())
            throw std::runtime_error(path + " must combine adjacent bands of the same size.");
    } else
        throw std::runtime_error(path + " has an unknown measurement kind.");
    return feature;
}

struct Report
{
    json   data;
    size_t issues = 0;
    double penalty = 0.;

    explicit Report(const DesignPartSpec& spec)
        : data({{"part", spec.part}, {"issues", json::array()}, {"holes", json::array()}, {"solids", 0}, {"size_mm", nullptr}})
    {}

    void issue(const char* code, const char* repair, json detail, double cost)
    {
        if (++issues <= MAX_ISSUES) {
            detail["code"] = code;
            detail["repair"] = repair;
            data["issues"].push_back(std::move(detail));
        }
        penalty += cost;
    }

    DesignCheck finish(bool valid_mesh)
    {
        const int score = valid_mesh ? std::max(1, 100 - int(std::round(penalty))) : 0;
        data["issue_count"] = issues;
        data["score"] = score;
        data["passed"] = issues == 0;
        data["mesh_valid"] = valid_mesh;
        return {issues == 0, score, std::move(data)};
    }
};

// Components of edge-connected faces. Also used for the loops on a bore section.
class Components
{
    std::vector<unsigned> parent;
public:
    explicit Components(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }

    unsigned root(unsigned i)
    {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    }

    void join(unsigned a, unsigned b)
    {
        a = root(a);
        b = root(b);
        parent[std::max(a, b)] = std::min(a, b);
    }
};

std::uint64_t edge_key(unsigned a, unsigned b)
{
    return (std::uint64_t(std::min(a, b)) << 32) | std::max(a, b);
}

struct Bounds
{
    Vec3d low = Vec3d::Constant(std::numeric_limits<double>::max());
    Vec3d high = -low;
    void include(const Vec3d& p)
    {
        low = low.cwiseMin(p);
        high = high.cwiseMax(p);
    }
};

// A flat-sided body can carry raised decoration. Find the dominant exterior
// plane on each side independently of the requested size. Inner cavity walls
// face the opposite way. Weight by projected area, never by triangle count.
std::optional<std::pair<double, double>> body_planes(const indexed_triangle_set& mesh, const Bounds& bounds, int axis)
{
    struct Side {
        std::map<float, double> planes;
        double projected = 0.;
    };
    std::array<Side, 2> sides;
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    const double middle = (bounds.low[axis] + bounds.high[axis]) * 0.5;
    for (const auto& face : mesh.indices) {
        const auto& a = mesh.vertices[face[0]];
        const auto& b = mesh.vertices[face[1]];
        const auto& c = mesh.vertices[face[2]];
        // Ignore relief wholly outside a pair of previously measured walls.
        const auto outside = [&](int dir) {
            return std::min({a[dir], b[dir], c[dir]}) >= bounds.high[dir] ||
                   std::max({a[dir], b[dir], c[dir]}) <= bounds.low[dir];
        };
        if (outside(u) || outside(v))
            continue;
        const double area = (double(b[u]) - a[u]) * (double(c[v]) - a[v]) - (double(c[u]) - a[u]) * (double(b[v]) - a[v]);
        const double position = (double(a[axis]) + b[axis] + c[axis]) / 3.;
        if ((position - middle) * area <= 0.)
            continue;
        auto& side = sides[area > 0.];
        side.projected += std::abs(area);
        if (a[axis] == b[axis] && a[axis] == c[axis])
            side.planes[a[axis]] += std::abs(area);
    }
    double planes[2];
    for (int i = 0; i < 2; ++i) {
        const auto& side = sides[i];
        const auto plane = std::find_if(side.planes.begin(), side.planes.end(),
                                        [&](const auto& p) { return p.second > 0.5 * side.projected; });
        if (plane == side.planes.end())
            return std::nullopt;
        planes[i] = plane->first;
    }
    return std::make_pair(planes[0], planes[1]);
}

// On an open box a projecting band can have more horizontal area than the
// narrow rim. Re-evaluate the height inside the measured side walls. Apply
// the same rule to every axis so it also works for a part on its side.
Bounds body_bounds(const indexed_triangle_set& mesh, const Bounds& bounds, const Vec3d& requested)
{
    Bounds first;
    for (int axis = 0; axis < 3; ++axis) {
        if (requested[axis] <= 0.)
            continue;
        if (const auto planes = body_planes(mesh, bounds, axis)) {
            first.low[axis] = planes->first;
            first.high[axis] = planes->second;
        }
    }
    Bounds result = first;
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        if (requested[axis] <= 0. || first.low[u] >= first.high[u] || first.low[v] >= first.high[v])
            continue;
        Bounds region = first;
        region.low[axis] = bounds.low[axis];
        region.high[axis] = bounds.high[axis];
        if (const auto planes = body_planes(mesh, region, axis)) {
            result.low[axis] = planes->first;
            result.high[axis] = planes->second;
        }
    }
    return result;
}

// Check the actual data, including the indices, before calling any mesh routines.
// Cached STL statistics may be stale or may include errors repaired during import.
bool topology(const indexed_triangle_set& mesh, Bounds& bounds, size_t& solids, Report& result)
{
    struct Edge { unsigned a, b, face; };
    const auto& vertices = mesh.vertices;
    const auto& faces = mesh.indices;
    if (faces.empty() || vertices.empty()) {
        result.issue("empty_mesh", "Make this part produce a solid with nonzero thickness.", {{"triangles", faces.size()}}, 0.);
        return false;
    }
    if (faces.size() > MAX_FACES || vertices.size() > 3 * MAX_FACES) {
        result.issue("mesh_too_large", "Reduce tessellation before validation.",
                     {{"triangles", faces.size()}, {"limit", MAX_FACES}, {"vertices", vertices.size()}}, 0.);
        return false;
    }
    for (size_t i = 0; i < vertices.size(); ++i)
        if (!vertices[i].allFinite()) {
            result.issue("invalid_vertex", "Remove non-finite vertex coordinates.", {{"vertex", i}}, 0.);
            return false;
        }
    std::vector<Edge> edges;
    edges.reserve(3 * faces.size());
    for (unsigned i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        for (int j = 0; j < 3; ++j)
            if (size_t(f[j]) >= vertices.size()) {
                result.issue("invalid_index", "Rebuild this face with existing vertices.", {{"face", i}, {"index", f[j]}}, 0.);
                return false;
            }
        const Vec3d a = vertices[f[0]].cast<double>(), b = vertices[f[1]].cast<double>(), c = vertices[f[2]].cast<double>();
        if ((b - a).cross(c - a).squaredNorm() == 0.) {
            result.issue("degenerate_face", "Remove coincident or collinear triangle corners.", {{"face", i}, {"at_mm", xyz(a)}}, 0.);
            return false;
        }
        bounds.include(a);
        bounds.include(b);
        bounds.include(c);
        for (int j = 0; j < 3; ++j)
            edges.push_back({unsigned(f[j]), unsigned(f[(j + 1) % 3]), i});
    }
    result.data["size_mm"] = xyz(bounds.high - bounds.low);
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
        return edge_key(a.a, a.b) < edge_key(b.a, b.b);
    });
    Components connected(faces.size());
    size_t open = 0, multiple = 0, flipped = 0;
    Vec3d location = Vec3d::Zero();
    for (size_t i = 0; i < edges.size();) {
        const auto& e = edges[i];
        size_t end = i + 1;
        while (end < edges.size() && edge_key(e.a, e.b) == edge_key(edges[end].a, edges[end].b))
            ++end;
        if (end == i + 1)
            ++open;
        else if (end > i + 2)
            ++multiple;
        else if (e.a == edges[i + 1].a)
            ++flipped;
        else
            connected.join(e.face, edges[i + 1].face);
        if (open + multiple + flipped == 1 && (end != i + 2 || e.a == edges[i + 1].a))
            location = 0.5 * (vertices[e.a].cast<double>() + vertices[e.b].cast<double>());
        i = end;
    }
    if (open || multiple || flipped) {
        result.issue("invalid_edges", "Close boundaries, union touching solids and orient adjacent faces consistently.",
                     {{"open_edges", open}, {"nonmanifold_edges", multiple}, {"reversed_edges", flipped}, {"at_mm", xyz(location)}}, 0.);
        return false;
    }
    // A hollow solid can have a separate, inward-facing shell around its cavity.
    // Count outward shells rather than counting every connected surface as a solid.
    std::vector<double> volumes(faces.size(), 0.);
    std::vector<unsigned> incident(vertices.size(), unsigned(faces.size()));
    for (unsigned i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        const unsigned component = connected.root(i);
        for (int j = 0; j < 3; ++j) {
            unsigned& shell = incident[f[j]];
            if (shell != faces.size() && shell != component) {
                result.issue("nonmanifold_vertex", "Separate solids touching at a single point or give them a shared volume.",
                             {{"at_mm", xyz(vertices[f[j]].cast<double>())}}, 0.);
                return false;
            }
            shell = component;
        }
        const Vec3d ref = vertices[faces[component][0]].cast<double>();
        const Vec3d a = vertices[f[0]].cast<double>() - ref, b = vertices[f[1]].cast<double>() - ref, c = vertices[f[2]].cast<double>() - ref;
        volumes[component] += a.dot(b.cross(c)) / 6.;
    }
    double volume = 0.;
    for (unsigned i = 0; i < faces.size(); ++i)
        if (connected.root(i) == i) {
            if (volumes[i] == 0.) {
                result.issue("zero_volume", "Give this shell positive thickness.", {{"at_mm", xyz(vertices[faces[i][0]].cast<double>())}}, 0.);
                return false;
            }
            solids += volumes[i] > 0.;
            volume += volumes[i];
        }
    result.data["solids"] = solids;
    result.data["volume_mm3"] = volume;
    if (volume <= 0.) {
        result.issue("invalid_volume", "Orient the outside faces outwards.", {{"measured_mm3", volume}}, 0.);
        return false;
    }
    // An isolated backwards solid is not a cavity. Test a point on each inward
    // shell against the winding number of all other shells, bounding total work.
    size_t probes = 0;
    for (unsigned i = 0; i < faces.size(); ++i) {
        if (volumes[i] >= 0.)
            continue;
        if ((probes += faces.size()) > 8000000) {
            result.issue("shell_limit", "Reduce tessellation or the number of enclosed cavities.", {{"triangles", faces.size()}}, 0.);
            return false;
        }
        const auto& face = faces[i];
        const Vec3d p = (vertices[face[0]].cast<double>() + vertices[face[1]].cast<double>() + vertices[face[2]].cast<double>()) / 3.;
        double angle = 0.;
        for (unsigned k = 0; k < faces.size(); ++k) {
            if (connected.root(k) == i)
                continue;
            const auto& f = faces[k];
            const Vec3d a = (vertices[f[0]].cast<double>() - p).normalized();
            const Vec3d b = (vertices[f[1]].cast<double>() - p).normalized();
            const Vec3d c = (vertices[f[2]].cast<double>() - p).normalized();
            angle += 2. * std::atan2(a.dot(b.cross(c)), 1. + a.dot(b) + b.dot(c) + a.dot(c));
        }
        if (std::abs(angle - 4. * PI) > 1e-4) {
            result.issue("inverted_shell", "Orient the outside of this disconnected shell outwards.", {{"at_mm", xyz(p)}}, 0.);
            return false;
        }
    }
    return true;
}

double cross2(const Vec2d& a, const Vec2d& b) { return a.x() * b.y() - a.y() * b.x(); }

double segment_distance2(const Vec2d& a, const Vec2d& b)
{
    const Vec2d edge = b - a;
    const double d2 = edge.squaredNorm();
    return d2 == 0. ? a.squaredNorm() : (a + std::clamp(-a.dot(edge) / d2, 0., 1.) * edge).squaredNorm();
}

struct DiameterRange
{
    double low = std::numeric_limits<double>::max();
    double high = 0.;
};

// Intersect the mesh with a plane normal to the hole. Join adjacent segments by
// their original mesh edge. A point in a through-hole sits inside both an inner
// and an outer contour. An exterior point or open slot does not.
class BoreSection
{
    struct CutPoint
    {
        unsigned face;
        Vec2d    point;
    };
    struct Chord
    {
        unsigned face;
        Vec2d    a, b;
    };
    Components                                  loops;
    std::unordered_map<std::uint64_t, CutPoint> on_edge;
    std::vector<unsigned>                       crossings;
    std::vector<Chord>                          chords;
public:
    explicit BoreSection(size_t n) : loops(n) {}

    void segment(unsigned face, const stl_triangle_vertex_indices& indices, const Vec3d p[3], const Vec2d xy[3],
                 int axis, double plane, bool upper_end, bool measure = false)
    {
        // Use the positive-side limit, except at the upper end of the part.
        // This half-open rule also works when the section is exactly at zero.
        auto below = [&](int j) { return upper_end ? p[j][axis] < plane : p[j][axis] <= plane; };
        Vec2d ends[2];
        int n = 0;
        for (int j = 0; j < 3; ++j) {
            const int k = (j + 1) % 3;
            if (below(j) == below(k))
                continue;
            // Adjacent faces traverse their common edge in opposite directions.
            // Recomputing its cut can round to opposite sides of the parity ray.
            const auto key = edge_key(indices[j], indices[k]);
            if (const auto it = on_edge.find(key); it != on_edge.end()) {
                loops.join(face, it->second.face);
                ends[n++] = it->second.point;
                on_edge.erase(it);
                continue;
            }
            Vec2d& point = ends[n++];
            if (p[j][axis] == plane || p[k][axis] == plane)
                point = xy[p[j][axis] == plane ? j : k];
            else {
                const double t = (plane - p[j][axis]) / (p[k][axis] - p[j][axis]);
                point = xy[j] + t * (xy[k] - xy[j]);
            }
            on_edge.emplace(key, CutPoint{face, point});
        }
        if (measure && n == 2)
            chords.push_back({face, ends[0], ends[1]});
        if (n == 2 && (ends[0].y() > 0.) != (ends[1].y() > 0.) &&
            cross2(ends[0], ends[1]) / (ends[1].y() - ends[0].y()) > 0.)
            crossings.push_back(face);
    }

    std::set<unsigned> enclosing_loops()
    {
        std::set<unsigned> odd;
        for (unsigned face : crossings) {
            const unsigned loop = loops.root(face);
            if (!odd.insert(loop).second)
                odd.erase(loop);
        }
        return odd;
    }

    bool enclosed()
    {
        const auto count = enclosing_loops().size();
        return count >= 2 && count % 2 == 0;
    }

    // Visit the contour bordering the free space around the probe, ignoring
    // exterior walls and other cutouts in this plane.
    template<class Visitor> bool opening_vertices(Visitor visit)
    {
        const auto odd = enclosing_loops();
        if (odd.empty() || odd.size() % 2 != 0)
            return false;
        double nearest = std::numeric_limits<double>::max();
        unsigned selected = 0;
        for (const Chord& chord : chords) {
            const auto loop = loops.root(chord.face);
            if (!odd.count(loop))
                continue;
            const double d2 = segment_distance2(chord.a, chord.b);
            if (d2 < nearest) {
                nearest = d2;
                selected = loop;
            }
        }
        for (const Chord& chord : chords)
            if (loops.root(chord.face) == selected) {
                visit(chord.a);
                visit(chord.b);
            }
        return true;
    }

    // Measure both the closest point on a facet and the outermost vertex.
    // A polygon's vertex diameter alone overstates the shaft that can fit.
    std::optional<DiameterRange> diameters(bool inside)
    {
        const auto odd = enclosing_loops();
        if (odd.empty() || (inside && odd.size() % 2 != 0))
            return std::nullopt;
        std::map<unsigned, DiameterRange> ranges;
        for (const Chord& chord : chords) {
            const auto loop = loops.root(chord.face);
            if (!odd.count(loop))
                continue;
            auto& range = ranges[loop];
            range.low = std::min(range.low, 2. * std::sqrt(segment_distance2(chord.a, chord.b)));
            range.high = std::max(range.high, 2. * std::max(chord.a.norm(), chord.b.norm()));
        }
        std::optional<DiameterRange> chosen;
        for (const auto& entry : ranges)
            if (!chosen || (inside ? entry.second.low < chosen->low : entry.second.high > chosen->high))
                chosen = entry.second;
        return chosen;
    }
};

// Bound extra mesh scans across all features and paired-hole probes,
// including unsuccessful searches.
struct FeatureLimit {};
struct FeatureBudget
{
    size_t remaining = 24000000;
    void scan(const indexed_triangle_set& mesh)
    {
        if (mesh.indices.size() > remaining)
            throw FeatureLimit{};
        remaining -= mesh.indices.size();
    }
};

struct BoreStation
{
    double        position;
    DiameterRange diameter;
};

std::optional<std::array<BoreStation, 2>> paired_bore(const indexed_triangle_set& mesh, const DesignHole& hole,
                                                      double tolerance, FeatureBudget& budget);

// The limiting radius of a straight cylinder is the distance from its axis
// to the nearest projected triangle. This catches even a very thin obstruction
// between two sampled heights, including a blind end or a stepped bore.
void hole_check(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignHole& hole, size_t index,
                double default_tolerance, FeatureBudget& budget, Report& result, bool feature = false)
{
    const int axis = hole.axis - 'x', u = (axis + 1) % 3, v = (axis + 2) % 3;
    const Vec3d& center = hole.center_mm;
    const double tolerance = hole.tolerance_mm.value_or(default_tolerance);
    const char* group = feature ? "features" : "holes";
    json measured = {{feature ? "feature" : "hole", index}, {"axis", std::string(1, hole.axis)}, {"center_mm", xyz(center)},
                     {"expected_mm", hole.diameter_mm}, {"tolerance_mm", tolerance}, {"measured_mm", nullptr}};
    if (feature)
        measured["kind"] = "bore";
    if (hole.nominal_mm > 0.)
        measured["nominal_mm"] = hole.nominal_mm;
    auto fail = [&](const char* code, const char* repair, double penalty) {
        result.issue(code, repair, measured, penalty);
        measured["status"] = code;
        result.data[group].push_back(measured);
    };
    if ((center.array() < bounds.low.array()).any() || (center.array() > bounds.high.array()).any())
        return fail("hole_outside", "Put the requested center on the part in program coordinates.", 30.);

    BoreSection section(mesh.indices.size());
    double best = std::numeric_limits<double>::max();
    Vec3d nearest = center;
    for (unsigned i = 0; i < mesh.indices.size(); ++i) {
        const auto& f = mesh.indices[i];
        Vec3d p[3];
        Vec2d xy[3];
        for (int j = 0; j < 3; ++j) {
            p[j] = mesh.vertices[f[j]].cast<double>();
            xy[j] = Vec2d(p[j][u] - center[u], p[j][v] - center[v]);
        }
        const double a = cross2(xy[1], xy[2]), b = cross2(xy[2], xy[0]), c = cross2(xy[0], xy[1]);
        if ((a + b + c) != 0. && ((a >= 0. && b >= 0. && c >= 0.) || (a <= 0. && b <= 0. && c <= 0.))) {
            nearest = (a * p[0] + b * p[1] + c * p[2]) / (a + b + c);
            best = 0.;
            break;
        }
        section.segment(i, f, p, xy, axis, center[axis], center[axis] == bounds.high[axis]);
        for (int j = 0; j < 3; ++j) {
            const int k = (j + 1) % 3;
            const Vec2d edge = xy[k] - xy[j];
            const double length2 = edge.squaredNorm();
            const double t = length2 == 0. ? 0. : std::clamp(-xy[j].dot(edge) / length2, 0., 1.);
            const double d2 = (xy[j] + t * edge).squaredNorm();
            if (d2 < best) {
                best = d2;
                nearest = p[j] + t * (p[k] - p[j]);
            }
        }
    }

    const double diameter = 2. * std::sqrt(best);
    measured["at_mm"] = xyz(nearest);
    if (diameter == 0.) {
        measured["measured_mm"] = 0.;
        return fail("hole_blocked", "Extend the cut through the entire part and remove material on this axis.", 30.);
    }
    if (hole.paired || !section.enclosed()) {
        try {
            const auto pair = paired_bore(mesh, hole, tolerance, budget);
            if (!pair && hole.paired)
                return fail("paired_bore_missing", "Provide two separated closed bores on the common pin axis.", 30.);
            if (!pair) {
                // A free centerline still gives a clearance bound. It cannot
                // prove that there is a closed bore at the requested station.
                measured["clearance_diameter_mm"] = diameter;
                return fail("hole_not_enclosed", "Place the axial station inside a closed wall or between two coaxial bores.", 30.);
            }
            bool matches = true;
            for (const BoreStation& station : *pair) {
                measured["paired_sections_axis_min_max_mm"].push_back({station.position, station.diameter.low, station.diameter.high});
                matches &= station.diameter.low >= hole.diameter_mm - tolerance - 1e-6 &&
                           station.diameter.high <= hole.diameter_mm + tolerance + 1e-6;
            }
            if (!matches)
                return fail("hole_diameter", "Both walls need round bores centered on the same axis at the requested diameter.", 30.);
        } catch (const FeatureLimit&) {
            return fail("feature_limit", "Reduce tessellation or specify the axial station inside a closed bore wall.", 30.);
        }
    }
    measured["measured_mm"] = diameter;
    if (diameter <= hole.nominal_mm)
        return fail("no_screw_clearance", "Increase the through diameter beyond the nominal screw size.", 25.);
    const double error = std::abs(diameter - hole.diameter_mm);
    if (error > tolerance + 1e-6)
        return fail("hole_diameter", "Adjust the cut or center to give the requested clear diameter along the full axis.",
                    10. + 20. * std::min(1., error / hole.diameter_mm));
    measured["status"] = "passed";
    result.data[group].push_back(std::move(measured));
}

BoreSection mesh_section(const indexed_triangle_set& mesh, int axis, const Vec3d& center, double plane, FeatureBudget& budget,
                         const Vec2d& slope = Vec2d::Zero())
{
    budget.scan(mesh);
    BoreSection section(mesh.indices.size());
    const bool inclined = !slope.isZero(0.);
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    for (unsigned i = 0; i < mesh.indices.size(); ++i) {
        const auto& f = mesh.indices[i];
        Vec3d p[3];
        Vec2d xy[3];
        for (int j = 0; j < 3; ++j) {
            p[j] = mesh.vertices[f[j]].cast<double>();
            xy[j] = Vec2d(p[j][u] - center[u], p[j][v] - center[v]);
        }
        // Shear only the axial coordinate. Contour measurements stay in the transverse plane.
        if (inclined)
            for (int j = 0; j < 3; ++j)
                p[j][axis] -= slope.dot(xy[j]);
        section.segment(i, f, p, xy, axis, plane, false, true);
    }
    return section;
}

std::optional<DiameterRange> section_diameters(const indexed_triangle_set& mesh, int axis, const Vec3d& center,
                                               double plane, bool inside, FeatureBudget& budget)
{
    return mesh_section(mesh, axis, center, plane, budget).diameters(inside);
}

// Intersect the complete axis line with oriented faces. Coalesce two hits on
// the diagonal of a planar face. An ambiguous grazing ray cannot prove a gap.
std::optional<std::vector<double>> axis_hits(const indexed_triangle_set& mesh, int axis, const Vec3d& probe, FeatureBudget& budget)
{
    budget.scan(mesh);
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    std::vector<std::pair<double, bool>> hits;
    for (const auto& f : mesh.indices) {
        Vec2d q[3];
        for (int i = 0; i < 3; ++i) {
            const auto& p = mesh.vertices[f[i]];
            q[i] = Vec2d(p[u] - probe[u], p[v] - probe[v]);
        }
        const double a = cross2(q[1], q[2]), b = cross2(q[2], q[0]), c = cross2(q[0], q[1]);
        const double det = a + b + c;
        if (std::abs(det) < 1e-12 || (std::min({a, b, c}) < -1e-12 && std::max({a, b, c}) > 1e-12))
            continue;
        const double at = (mesh.vertices[f[0]][axis] * a + mesh.vertices[f[1]][axis] * b + mesh.vertices[f[2]][axis] * c) / det;
        hits.emplace_back(at, det > 0.);
        if (hits.size() > 4096)
            throw FeatureLimit{};
    }
    std::sort(hits.begin(), hits.end());
    std::vector<double> out;
    for (const auto& [at, leaving] : hits) {
        const bool duplicate = !out.empty() && std::abs(out.back() - at) <= 1e-6;
        if (leaving != ((out.size() % 2 == 1) != duplicate))
            return std::nullopt;
        if (!duplicate)
            out.push_back(at);
    }
    if (out.size() % 2)
        return std::nullopt;
    return out;
}

// A common pin can be specified midway between two ears, where the normal
// section contains no bore. Four parallel rays just outside the tolerated
// opening must agree on two material spans separated by the declared point.
// Check the full contour midway through each common span. Never move the
// requested axis or replace the full-length clearance check above.
std::optional<std::array<BoreStation, 2>> paired_bore(const indexed_triangle_set& mesh, const DesignHole& hole,
                                                      double tolerance, FeatureBudget& budget)
{
    const int axis = hole.axis - 'x';
    const Vec3d& center = hole.center_mm;
    const double radius = 0.5 * (hole.diameter_mm + tolerance) + 0.001;
    const double infinity = std::numeric_limits<double>::infinity();
    std::array<double, 2> low{-infinity, -infinity}, high{infinity, infinity};
    double gap_low = -infinity, gap_high = infinity;
    for (int transverse : {(axis + 1) % 3, (axis + 2) % 3}) {
        for (double offset : {-radius, radius}) {
            Vec3d probe = center;
            probe[transverse] += offset;
            const auto hits = axis_hits(mesh, axis, probe, budget);
            if (!hits || hits->size() != 4)
                return std::nullopt;
            gap_low = std::max(gap_low, (*hits)[1]);
            gap_high = std::min(gap_high, (*hits)[2]);
            // Explicit shared-pin probes can start within either ear. The
            // implicit fallback requires a station strictly between them.
            if (gap_low >= gap_high || (!hole.paired && (gap_low >= center[axis] || gap_high <= center[axis])))
                return std::nullopt;
            for (size_t i = 0; i < 2; ++i) {
                low[i] = std::max(low[i], (*hits)[2 * i]);
                high[i] = std::min(high[i], (*hits)[2 * i + 1]);
            }
        }
    }
    std::array<BoreStation, 2> out;
    for (size_t i = 0; i < out.size(); ++i) {
        if (high[i] - low[i] <= 1e-6)
            return std::nullopt;
        const double station = 0.5 * (low[i] + high[i]);
        const auto range = section_diameters(mesh, axis, center, station, true, budget);
        if (!range)
            return std::nullopt;
        out[i] = BoreStation{station, *range};
    }
    return out;
}

// Clip every triangle to the open half-space above the pocket floor. Project
// its edges onto the transverse plane. A full-depth shaft is limited by the
// nearest such edge, even if a constriction falls between the section planes.
template<class Visitor>
bool projected_edges(const indexed_triangle_set& mesh, int axis, const Vec3d& center, double floor, double sign,
                     FeatureBudget& budget, Visitor visit)
{
    budget.scan(mesh);
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    for (const auto& f : mesh.indices) {
        Vec2d clipped[4];
        int n = 0;
        for (int j = 0; j < 3; ++j) {
            const auto& a = mesh.vertices[f[j]];
            const auto& b = mesh.vertices[f[(j + 1) % 3]];
            const double da = sign * (a[axis] - floor), db = sign * (b[axis] - floor);
            const Vec2d xy(a[u] - center[u], a[v] - center[v]);
            if (da > 1e-6)
                clipped[n++] = xy;
            if ((da > 1e-6) != (db > 1e-6)) {
                const double t = std::clamp(da / (da - db), 0., 1.);
                clipped[n++] = xy + t * (Vec2d(b[u] - center[u], b[v] - center[v]) - xy);
            }
        }
        for (int j = 0; j < n; ++j)
            if (!visit(clipped[j], clipped[(j + 1) % n]))
                return false;
    }
    return true;
}

double pocket_clearance(const indexed_triangle_set& mesh, int axis, const Vec3d& center, double floor, double sign, FeatureBudget& budget)
{
    double best = std::numeric_limits<double>::max();
    projected_edges(mesh, axis, center, floor, sign, budget, [&](const Vec2d& a, const Vec2d& b) {
        best = std::min(best, segment_distance2(a, b));
        return true;
    });
    return 2. * std::sqrt(best);
}

struct FreeGap
{
    Vec3d  center;
    double low, high;
};

// Look just above upward-facing floors. Do not select by similarity to the
// requested width: every supported opening sampled must agree on both walls.
std::optional<FreeGap> seat_gap(const indexed_triangle_set& mesh, const Bounds& bounds, int axis, int up, FeatureBudget& budget)
{
    budget.scan(mesh);
    const int across = 3 - axis - up;
    std::set<double> seats;
    for (const auto& f : mesh.indices) {
        const Vec3d a = mesh.vertices[f[0]].cast<double>();
        const Vec3d b = mesh.vertices[f[1]].cast<double>();
        const Vec3d c = mesh.vertices[f[2]].cast<double>();
        const double elevation = std::max({a[up], b[up], c[up]});
        if (elevation <= bounds.low[up] || elevation + 0.005 >= bounds.high[up] ||
            (b - a).cross(c - a).normalized()[up] < 0.99999)
            continue;
        seats.insert(elevation);
        if (seats.size() > 64)
            return std::nullopt;
    }
    std::optional<FreeGap> measured;
    for (double seat : seats)
        for (double fraction : {0.05, 0.15, 0.25, 0.5, 0.75, 0.85, 0.95}) {
            Vec3d point = (bounds.low + bounds.high) * 0.5;
            point[up] = seat + 0.005;
            point[across] = bounds.low[across] + fraction * (bounds.high[across] - bounds.low[across]);
            const auto ends = axis_hits(mesh, axis, point, budget);
            if (!ends)
                continue;
            for (size_t j = 1; j + 1 < ends->size(); j += 2) {
                const double lo = (*ends)[j], hi = (*ends)[j + 1];
                point[axis] = 0.5 * (lo + hi);
                const auto floors = axis_hits(mesh, up, point, budget);
                if (!floors)
                    continue;
                const auto below = std::lower_bound(floors->begin(), floors->end(), point[up]);
                if (below == floors->begin() || (below - floors->begin()) % 2 || seat - *std::prev(below) > 0.02)
                    continue;
                if (measured && (std::abs(measured->low - lo) > 0.02 || std::abs(measured->high - hi) > 0.02 ||
                                 std::abs(measured->center[up] - point[up]) > 0.02))
                    return std::nullopt;
                measured = FreeGap{point, lo, hi};
            }
        }
    return measured;
}

std::optional<FreeGap> measure_gap(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignFeature& f, FeatureBudget& budget)
{
    const int axis = f.axis - 'x';
    if (!f.center_mm)
        return seat_gap(mesh, bounds, axis, f.up - 'x', budget);
    const auto ends = axis_hits(mesh, axis, *f.center_mm, budget);
    if (ends)
        for (size_t j = 1; j + 1 < ends->size(); j += 2)
            if ((*ends)[j] < (*f.center_mm)[axis] && (*f.center_mm)[axis] < (*ends)[j + 1])
                return FreeGap{*f.center_mm, (*ends)[j], (*ends)[j + 1]};
    return std::nullopt;
}

// Measure the complete run of each tread or outside shaft wall. Its first
// and last axial coordinates locate both shoulders even when a midpoint
// section would fall entirely inside a band of the wrong length.
bool check_bands(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignFeature& f, double limit,
                 FeatureBudget& budget, json& detail)
{
    const bool steps = f.kind == "steps";
    const auto& values = steps ? f.heights_mm : f.diameters_mm;
    const int axis = f.axis - 'x', up = f.up - 'x', across = 3 - up - axis;
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    if (values.size() < 2 || values.size() > MAX_BANDS || values.size() != f.lengths_mm.size() ||
        (steps && (up < 0 || up > 2 || up == axis)))
        throw std::runtime_error("Invalid step or shaft bands.");
    struct Band {
        double start = std::numeric_limits<double>::max(), end = std::numeric_limits<double>::lowest();
        double low = std::numeric_limits<double>::max(), high = 0., area = 0.;
    };
    std::vector<Band> bands(values.size());
    std::vector<double> cuts{bounds.low[axis]};
    for (double length : f.lengths_mm)
        cuts.push_back(cuts.back() + length);
    const Vec3d center = (bounds.low + bounds.high) * 0.5;
    detail["expected_mm"] = cuts.back() - cuts.front();
    detail["measured_mm"] = bounds.high[axis] - bounds.low[axis];
    detail["expected_lengths_mm"] = f.lengths_mm;
    detail[steps ? "expected_heights_mm" : "expected_diameters_mm"] = values;
    if (steps)
        detail["up"] = std::string(1, f.up);
    bool ok = std::abs(bounds.high[axis] - cuts.back()) <= limit;
    budget.scan(mesh);
    for (const auto& face : mesh.indices) {
        Vec3d p[3];
        for (int j = 0; j < 3; ++j)
            p[j] = mesh.vertices[face[j]].cast<double>();
        const Vec3d normal = (p[1] - p[0]).cross(p[2] - p[0]);
        const Vec3d mid = (p[0] + p[1] + p[2]) / 3.;
        const double norm = normal.norm();
        const double start = std::min({p[0][axis], p[1][axis], p[2][axis]});
        const double end = std::max({p[0][axis], p[1][axis], p[2][axis]});
        double low = std::numeric_limits<double>::max(), high = 0.;
        if (steps) {
            if (normal[up] < 0.99999 * norm) {
                // A full-width staircase has only a flat base, two side
                // planes and risers at the declared cuts. Interior walls
                // would hide a notch, a hollow tread or a missing corner.
                const auto on = [&](int a, double plane) {
                    return std::abs(normal[a]) >= 0.99999 * norm &&
                           std::abs(p[0][a] - plane) <= limit && std::abs(p[1][a] - plane) <= limit &&
                           std::abs(p[2][a] - plane) <= limit;
                };
                if (!on(up, bounds.low[up]) && !on(across, bounds.low[across]) && !on(across, bounds.high[across]) &&
                    std::none_of(cuts.begin(), cuts.end(), [&](double cut) { return on(axis, cut); })) {
                    if (!detail.contains("unexpected_wall_mm"))
                        detail["unexpected_wall_mm"] = xyz(mid);
                    ok = false;
                }
                continue;
            }
            low = std::min({p[0][up], p[1][up], p[2][up]}) - bounds.low[up];
            high = std::max({p[0][up], p[1][up], p[2][up]}) - bounds.low[up];
        } else {
            // End faces and inward-facing bore walls do not set outside
            // diameter. Measure the actual projected chords, including any
            // taper or short neck between inspection planes.
            if (std::abs(normal[axis]) >= 0.99999 * norm ||
                normal[u] * (mid[u] - center[u]) + normal[v] * (mid[v] - center[v]) <= 0.)
                continue;
            Vec2d q[3];
            for (int j = 0; j < 3; ++j) {
                q[j] = Vec2d(p[j][u] - center[u], p[j][v] - center[v]);
                high = std::max(high, 2. * q[j].norm());
            }
            for (int j = 0; j < 3; ++j)
                low = std::min(low, 2. * std::sqrt(segment_distance2(q[j], q[(j + 1) % 3])));
        }
        size_t i = size_t(std::upper_bound(cuts.begin() + 1, cuts.end() - 1, mid[axis]) - cuts.begin() - 1);
        // A tiny triangle at a shoulder within tolerance may lie on the
        // other side of the nominal plane. Prefer its matching surface.
        if (low < values[i] - limit || high > values[i] + limit)
            for (size_t j = 0; j < bands.size(); ++j)
                if (start >= cuts[j] - limit && end <= cuts[j + 1] + limit &&
                    low >= values[j] - limit && high <= values[j] + limit) {
                    i = j;
                    break;
                }
        auto& band = bands[i];
        band.start = std::min(start, band.start);
        band.end   = std::max(end, band.end);
        band.low   = std::min(low, band.low);
        band.high  = std::max(high, band.high);
        if (steps)
            band.area += 0.5 * normal[up];
    }

    for (size_t i = 0; i < bands.size(); ++i) {
        const auto& band = bands[i];
        if (band.start >= band.end) {
            detail["bands"].push_back(nullptr);
            ok = false;
            continue;
        }
        const double length = band.end - band.start;
        bool matches = std::abs(band.start - cuts[i]) <= limit && std::abs(band.end - cuts[i + 1]) <= limit &&
                       std::abs(length - f.lengths_mm[i]) <= limit && band.low >= values[i] - limit && band.high <= values[i] + limit;
        if (steps) {
            const double width = bounds.high[across] - bounds.low[across];
            matches &= std::abs(band.area - width * length) <= limit * (width + length);
        } else {
            const auto section = section_diameters(mesh, axis, center, (band.start + band.end) * 0.5, false, budget);
            matches &= section && section->low >= values[i] - limit && section->high <= values[i] + limit;
        }
        detail["bands"].push_back({{"start_mm", band.start}, {"length_mm", length}, {"min_mm", band.low},
                                   {"max_mm", band.high}, {"passed", matches}});
        ok &= matches;
    }
    return ok;
}

// The transverse profile is either a rectangle or a segment swept by a disk.
// The outer tolerance bounds every vertex on a sampled opening. The inner
// tolerance must remain clear of every projected mesh edge through the cut.
struct CutProfile
{
    bool rounded;
    double half_length, half_width, margin;

    double distance2(const Vec2d& p) const
    {
        const double x = std::max(0., std::abs(p.x()) - (half_length - half_width));
        return x * x + p.y() * p.y();
    }

    bool contains(const Vec2d& p) const
    {
        if (!rounded)
            return std::abs(p.x()) <= half_length + margin && std::abs(p.y()) <= half_width + margin;
        const double r = half_width + margin;
        return distance2(p) <= r * r;
    }

    bool clear(const Vec2d& a, const Vec2d& b) const
    {
        if (rounded) {
            const double spine = half_length - half_width, r = half_width - margin;
            // Intersecting segments have zero separation. Otherwise one of
            // their four endpoints realizes the minimum distance.
            if ((a.y() > 0.) != (b.y() > 0.) && std::abs(cross2(a, b) / (b.y() - a.y())) <= spine)
                return false;
            const Vec2d end(spine, 0.);
            return std::min({distance2(a), distance2(b), segment_distance2(a - end, b - end),
                             segment_distance2(a + end, b + end)}) >= r * r;
        }
        // Clip the segment against the open inner rectangle.
        double lo = 0., hi = 1.;
        for (int i = 0; i < 2; ++i) {
            const double bound = (i == 0 ? half_length : half_width) - margin;
            const double delta = b[i] - a[i];
            if (delta == 0.) {
                if (std::abs(a[i]) >= bound)
                    return true;
                continue;
            }
            const double t1 = (-bound - a[i]) / delta, t2 = (bound - a[i]) / delta;
            lo = std::max(lo, std::min(t1, t2));
            hi = std::min(hi, std::max(t1, t2));
        }
        return lo >= hi;
    }
};

// An inclined face has axial height h + slope.dot(xy), relative to the
// requested center. The transverse dimensions stay in the original axes.
struct CutPlane
{
    double height = 0.;
    Vec2d  slope  = Vec2d::Zero();
};

// Probe the material just outside the tolerated opening. Each ray must
// enter and leave one wall. Opposite pairs must predict the same face
// heights at the center, independently along the two transverse axes.
bool inclined_cut_faces(const indexed_triangle_set& mesh, int axis, const Vec3d& center, const Vec2d& extent,
                        FeatureBudget& budget, CutPlane& low, CutPlane& high)
{
    std::array<CutPlane, 2> faces;
    for (int i = 0; i < 2; ++i) {
        const int transverse = (axis + i + 1) % 3;
        Vec3d probe = center;
        probe[transverse] -= extent[i];
        const auto minus = axis_hits(mesh, axis, probe, budget);
        if (!minus || minus->size() != 2)
            return false;
        probe[transverse] = center[transverse] + extent[i];
        const auto plus = axis_hits(mesh, axis, probe, budget);
        if (!plus || plus->size() != 2)
            return false;
        for (size_t side = 0; side < faces.size(); ++side) {
            const double a = (*minus)[side], b = (*plus)[side];
            const double height = 0.5 * (a + b);
            if (i == 1 && std::abs(height - faces[side].height) > 0.001)
                return false;
            faces[side].height   = height;
            faces[side].slope[i] = (b - a) / (2. * extent[i]);
        }
    }

    low = faces[0];
    high = faces[1];
    // Do not reinterpret a flat recess as a ramp. The two planes must
    // also stay in order across the full opening, including its corners.
    return std::max(low.slope.cwiseAbs().dot(extent), high.slope.cwiseAbs().dot(extent)) > 1e-6 &&
           high.height - low.height > (high.slope - low.slope).cwiseAbs().dot(extent) + 1e-6;
}

const char* check_cut(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignFeature& f, double limit,
                      FeatureBudget& budget, json& detail)
{
    const int axis = f.axis - 'x', along = f.along - 'x';
    if (along < 0 || along > 2 || axis == along || !(f.length_mm > 0.) || !(f.width_mm > 0.))
        throw std::runtime_error("Invalid window or slot axes or dimensions.");
    const bool blind = f.depth_mm > 0., high = f.side == "max";
    const double sign = high ? 1. : -1.;
    Vec3d center = f.center_mm.value_or((bounds.low + bounds.high) * 0.5);
    const double start = center[axis] = high ? bounds.high[axis] : bounds.low[axis];
    detail["center_mm"] = xyz(center);
    detail["along"] = std::string(1, f.along);
    detail["expected_mm"] = f.width_mm;
    detail["expected_length_mm"] = f.length_mm;
    detail["through"] = !blind;
    const auto ends = axis_hits(mesh, axis, center, budget);
    if (!ends)
        return "cut_unmeasurable";
    if (!blind && !ends->empty())
        return "cut_blocked";
    double depth = bounds.high[axis] - bounds.low[axis];
    if (blind) {
        detail["expected_depth_mm"] = f.depth_mm;
        if (ends->empty())
            return "cut_no_floor";
        depth = std::abs(start - (high ? ends->back() : ends->front()));
        detail["measured_depth_mm"] = depth;
        if (depth < 1e-6 || std::abs(depth - f.depth_mm) > limit)
            return "cut_depth";
    }
    const auto local = [swap = along != (axis + 1) % 3](const Vec2d& p) { return swap ? Vec2d(p.y(), p.x()) : p; };
    const CutProfile shape{f.kind == "slot", f.length_mm * 0.5, f.width_mm * 0.5,
                           std::min(limit * 0.5, 0.49 * std::min(f.width_mm, f.length_mm))};
    enum class Profile { Matches, Open, WrongSize };
    const auto check_sections = [&](const CutPlane& entry, const CutPlane& exit) {
        const double travel = exit.height - entry.height;
        const double inset = std::min(0.005 / std::abs(travel), 0.1);
        for (double t : {inset, 0.5, 1. - inset}) {
            const double plane = entry.height + t * travel;
            const Vec2d slope = (1. - t) * entry.slope + t * exit.slope;
            Vec2d low = Vec2d::Constant(std::numeric_limits<double>::max()), upper = -low;
            bool fits = true;
            auto section = mesh_section(mesh, axis, center, plane, budget, slope);
            const bool closed = section.opening_vertices([&](const Vec2d& vertex) {
                const Vec2d p = local(vertex);
                low = low.cwiseMin(p);
                upper = upper.cwiseMax(p);
                fits &= shape.contains(p);
            });
            detail["station_mm"] = plane;
            if (!closed)
                return Profile::Open;
            const Vec2d size = upper - low;
            detail["measured_mm"] = size.y();
            detail["measured_length_mm"] = size.x();
            if (!fits || std::abs(size.x() - f.length_mm) > limit || std::abs(size.y() - f.width_mm) > limit)
                return Profile::WrongSize;
        }
        return Profile::Matches;
    };

    auto profile = check_sections({start}, {start - sign * depth});
    if (profile == Profile::Open && !blind) {
        // Keep all three checks, following the two local faces instead of
        // sampling in empty space above or below a sloping part.
        CutPlane lower, upper;
        const Vec2d extent = local(Vec2d(shape.half_length, shape.half_width)) + Vec2d::Constant(shape.margin + 0.001);
        if (inclined_cut_faces(mesh, axis, center, extent, budget, lower, upper)) {
            detail["center_mm"][axis] = high ? upper.height : lower.height;
            profile = high ? check_sections(upper, lower) : check_sections(lower, upper);
        }
    }
    if (profile == Profile::Open)
        return "cut_not_enclosed";
    if (profile == Profile::WrongSize)
        return "cut_profile";
    // Include the exit face of a through cut, but exclude a blind floor.
    const double floor = start - sign * (depth + (blind ? 0. : 1.));
    if (!projected_edges(mesh, axis, center, floor, sign, budget, [&](const Vec2d& a, const Vec2d& b) {
            return shape.clear(local(a), local(b));
        }))
        return "cut_obstructed";
    return nullptr;
}

// The cable seat is intentionally open, so a conventional closed bore test
// cannot verify it. Check the back of the seat and both sidewalls at several
// stations. Inspect the projected entrance over its entire length as well.
bool check_clip(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignFeature& f,
                double limit, FeatureBudget& budget, json& detail)
{
    if (f.along < 'x' || f.along > 'z' || f.axis == f.along || !(f.diameter_mm > f.width_mm && f.width_mm > 0.))
        return false;
    const int axis = f.axis - 'x', open = f.along - 'x', across = 3 - axis - open;
    const double r = f.diameter_mm / 2.;
    Vec3d center = f.center_mm.value_or((bounds.low + bounds.high) * 0.5);
    center[axis] = (bounds.low[axis] + bounds.high[axis]) * 0.5;
    detail["along"] = std::string(1, f.along);
    detail["expected_opening_mm"] = f.width_mm;
    if (f.wall_mm > 0.)
        detail["expected_wall_mm"] = f.wall_mm;
    if (!f.center_mm) {
        const auto rear = axis_hits(mesh, open, center, budget);
        if (!rear || rear->size() != 2)
            return false;
        center[open] = rear->back() + r;
    }
    detail["center_mm"] = xyz(center);
    // Project from behind the part to reject any intrusion into the cable
    // path, including a ridge that falls between two sampled stations.
    const double clearance = pocket_clearance(mesh, axis, center, bounds.low[axis] - 1., 1., budget);
    detail["measured_mm"] = clearance;
    if (std::abs(clearance - f.diameter_mm) > limit)
        return false;
    for (double fraction : {0.17, 0.5, 0.83}) {
        Vec3d probe = center;
        probe[axis] = bounds.low[axis] + fraction * (bounds.high[axis] - bounds.low[axis]);
        const auto rear = axis_hits(mesh, open, probe, budget);
        if (!rear || rear->size() != 2 || std::abs(rear->back() + r - center[open]) > limit)
            return false;
        for (double offset : {-0.7, -0.4, 0.}) {
            probe[open] = center[open] + r * offset;
            const auto sides = axis_hits(mesh, across, probe, budget);
            if (!sides || sides->size() != 4)
                return false;
            const auto& x = *sides;
            const double half = r * std::sqrt(1. - offset * offset);
            if (std::abs(x[1] + half - center[across]) > limit || std::abs(x[2] - half - center[across]) > limit)
                return false;
            if (offset == 0. && f.wall_mm > 0.) {
                detail["walls_mm"] = {x[1] - x[0], x[3] - x[2]};
                if (std::abs(x[1] - x[0] - f.wall_mm) > limit || std::abs(x[3] - x[2] - f.wall_mm) > limit)
                    return false;
            }
        }
    }

    // Clip each face at the center plane. The nearest point on each jaw
    // determines the entrance. A triangle spanning the center blocks it.
    budget.scan(mesh);
    double left = -std::numeric_limits<double>::infinity(), right = -left;
    for (const auto& face : mesh.indices) {
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (int j = 0; j < 3; ++j) {
            const auto& a = mesh.vertices[face[j]];
            const auto& b = mesh.vertices[face[(j+1)%3]];
            const double da = a[open] - center[open], db = b[open] - center[open];
            const auto include = [&](double x) {
                lo = std::min(lo, x - center[across]);
                hi = std::max(hi, x - center[across]);
            };
            if (da >= 0.)
                include(a[across]);
            if ((da >= 0.) != (db >= 0.))
                include(a[across] + (b[across] - a[across]) * da / (da - db));
        }
        if (hi < lo)
            continue;
        if (hi < 0.)
            left = std::max(left, hi);
        else if (lo > 0.)
            right = std::min(right, lo);
        else
            return false;
    }
    if (!std::isfinite(left) || !std::isfinite(right))
        return false;
    detail["opening_mm"] = right - left;
    return std::abs(right - left - f.width_mm) <= limit && std::abs(left + right) <= 2. * limit;
}

void feature_check(const indexed_triangle_set& mesh, const Bounds& bounds, const DesignFeature& f, size_t index,
                   double part_tolerance, FeatureBudget& budget, Report& result)
{
    const bool gap = f.kind == "gap", pocket = f.kind == "pocket";
    const bool bands = f.kind == "steps" || f.kind == "shaft";
    const bool cut = f.kind == "window" || f.kind == "slot";
    if ((!cut && !bands && !gap && !pocket && f.kind != "cylinder" && f.kind != "bore" && f.kind != "clip") || f.axis < 'x' || f.axis > 'z' ||
        (f.center_mm && !f.center_mm->allFinite()) ||
        (gap && !f.center_mm && (f.up < 'x' || f.up > 'z' || f.axis == f.up)))
        throw std::runtime_error("Invalid geometric feature or probe axis.");
    const int axis = f.axis - 'x';
    const double tolerance = f.tolerance_mm.value_or(std::min(0.1, part_tolerance));
    if (f.kind == "bore") {
        if (!(f.diameter_mm > 0.))
            throw std::runtime_error("Specify a positive bore diameter.");
        DesignHole bore;
        bore.axis = f.axis;
        bore.diameter_mm = f.diameter_mm;
        bore.paired = f.paired;
        bore.center_mm = f.center_mm.value_or((bounds.low + bounds.high) * 0.5);
        return hole_check(mesh, bounds, bore, index, tolerance, budget, result, true);
    }
    const double limit = tolerance + 1e-6;
    json detail = {{"feature", index}, {"kind", f.kind}, {"axis", std::string(1, f.axis)},
                   {"expected_mm", gap ? f.width_mm : f.diameter_mm}, {"tolerance_mm", tolerance}, {"measured_mm", nullptr}};
    auto finish = [&](const char* status, const char* repair = nullptr) {
        detail["status"] = status;
        if (repair)
            result.issue(status, repair, detail, 25.);
        result.data["features"].push_back(std::move(detail));
    };
    try {
        if (cut) {
            if (const auto* error = check_cut(mesh, bounds, f, limit, budget, detail))
                return finish(error, "Check the cut center, length including both ends, width and clearance to the specified depth.");
            return finish("passed");
        }
        if (f.kind == "clip") {
            if (!check_clip(mesh, bounds, f, limit, budget, detail))
                return finish("clip_profile", "Check the round seat, side walls and open mouth. Use orca_cable_clip for a straight clip.");
            return finish("passed");
        }
        if (bands) {
            if (check_bands(mesh, bounds, f, limit, budget, detail))
                return finish("passed");
            if (f.kind == "steps")
                return finish("steps_profile", "Use full-width rectangular treads. Check each run length, riser position and height above the base.");
            return finish("shaft_profile", "Match each outside diameter and shoulder position along the declared shaft axis.");
        }
        if (gap) {
            detail["inferred"] = !f.center_mm;
            if (f.center_mm)
                detail["center_mm"] = xyz(*f.center_mm);
            const auto open = measure_gap(mesh, bounds, f, budget);
            if (!open)
                return finish("gap_unmeasurable", "Specify center_mm inside one free gap between two walls, just above the seat.");
            const double width = open->high - open->low;
            detail["center_mm"] = xyz(open->center);
            detail["walls_mm"] = {open->low, open->high};
            detail["measured_mm"] = width;
            if (std::abs(width - f.width_mm) > limit)
                return finish("gap_width", "Move the opposing walls to give the requested clear width at this point.");
            return finish("passed");
        }

        Vec3d center = f.center_mm.value_or((bounds.low + bounds.high) * 0.5);
        detail["center_mm"] = xyz(center);
        double start = bounds.low[axis], travel = bounds.high[axis] - start;
        double lead_fraction = 0.;
        if (pocket) {
            const bool high = f.side == "max";
            start = high ? bounds.high[axis] : bounds.low[axis];
            center[axis] = start;
            detail["center_mm"] = xyz(center);
            detail["expected_depth_mm"] = f.depth_mm;
            const auto ends = axis_hits(mesh, axis, center, budget);
            if (!ends || ends->empty())
                return finish("pocket_unmeasurable", "A blind pocket requires a floor on the declared axis. Check for a through cut.");
            const double floor = high ? ends->back() : ends->front();
            travel = floor - start;
            detail["floor_mm"] = floor;
            const double depth = std::abs(travel);
            if (depth < 1e-6)
                return finish("pocket_depth", "Open the pocket on the specified side and cut to the requested depth.");
            // A raised detail elsewhere can put the bounding face above the
            // actual mouth. Do not count open air as part of the blind cut.
            const double inset = std::min(0.005, 0.1 * depth);
            const double entry = start + std::copysign(inset, travel);
            const auto mouth = section_diameters(mesh, axis, center, entry, true, budget);
            if (!mouth) {
                detail["station_mm"] = entry;
                detail["face_to_floor_mm"] = depth;
                return finish("pocket_entry_unmeasurable",
                              "No closed mouth at the specified outer face. Check for a recessed opening or a raised detail.");
            }
            detail["measured_depth_mm"] = depth;
            // The library's 45-degree lead-in can extend beyond the midpoint
            // of a shallow cut. Shift the stations only if both edges of the
            // measured diameter range follow that slope and a bore remains.
            const double lead = inset + 0.5 * (mouth->high - f.diameter_mm);
            if (lead > 0.5 * depth && lead < 0.99 * depth) {
                const auto mid = section_diameters(mesh, axis, center, start + travel * 0.5, true, budget);
                const double change = depth - 2. * inset;
                if (mid && std::abs(mouth->high - mid->high - change) <= 0.01 * change &&
                    std::abs(mouth->low - mid->low - change) <= 0.01 * change) {
                    lead_fraction = lead / depth;
                    detail["estimated_lead_in_mm"] = lead;
                }
            }
        } else if (f.length_mm > 0.) {
            start = center[axis] - f.length_mm / 2.;
            travel = f.length_mm;
            if (start < bounds.low[axis] - 1e-6 || start + travel > bounds.high[axis] + 1e-6)
                return finish("cylinder_extent", "The requested cylinder length extends beyond the part.");
        }

        // Stay clear of end chamfers on an outside cylinder and of a lead-in
        // at the mouth of a pocket. The separate clearance test spans all depths.
        DiameterRange extent;
        json sampled = json::array();
        for (double fraction : {0.15, 0.325, 0.5, 0.675, 0.85}) {
            if (pocket && fraction < 0.5)
                continue;
            const double plane = start + travel * (lead_fraction + (1. - lead_fraction) * fraction);
            const auto section = section_diameters(mesh, axis, center, plane, pocket, budget);
            if (!section) {
                detail["station_mm"] = plane;
                return finish("feature_unmeasurable", "Check the declared axis and center. A closed contour must surround the probe.");
            }
            extent.low = std::min(extent.low, section->low);
            extent.high = std::max(extent.high, section->high);
            sampled.push_back({plane, section->low, section->high});
        }
        detail["sections_axis_min_max_mm"] = std::move(sampled);
        if (pocket)
            extent.low = std::min(extent.low, pocket_clearance(mesh, axis, center, start + travel, travel < 0. ? 1. : -1., budget));
        detail["measured_mm"] = extent.low;
        detail["max_diameter_mm"] = extent.high;
        detail["radial_variation_mm"] = (extent.high - extent.low) / 2.;
        if (pocket && std::abs(std::abs(travel) - f.depth_mm) > limit)
            return finish("pocket_depth", "Change the distance from the entry face to the bottom of the blind cut.");
        if (extent.low < f.diameter_mm - limit || extent.high > f.diameter_mm + limit) {
            if (pocket)
                return finish("pocket_diameter", "Check the minimum clear diameter to the floor. Increase facet count for a round bore.");
            return finish("cylinder_diameter", "Match the outside diameter along the axis. Check for taper, coarse facets or an offset center.");
        }
        finish("passed");
    } catch (const FeatureLimit&) {
        finish("feature_limit", "Reduce tessellation or provide an explicit gap center to bound the number of probes.");
    }
}
} // namespace

// A through opening is empty through the entire mesh, so check the
// projection rather than an arbitrary section or a model-selected probe.
// Use the actual contours, including rotated slots and internal obstructions.
json check_through_openings(const TriangleMesh& mesh, char axis, const json& target)
{
    json result = {{"target", target}, {"status", "unverified"}, {"axis", std::string(1, axis)}};
    const auto box = mesh.bounding_box();
    if (mesh.facets_count() > 50000 || box.min.cwiseAbs().maxCoeff() > 10000. || box.max.cwiseAbs().maxCoeff() > 10000.)
        return result;
    if (axis < 'x' || axis > 'z')
        return result;
    // Rotate the cut axis onto Z without copying the mesh. The other
    // coordinates are YZ, ZX or XY respectively.
    Transform3d transform = Transform3d::Identity();
    transform.linear().setZero();
    for (int i = 0; i < 3; ++i)
        transform.linear()(i, (axis - 'x' + i + 1) % 3) = 1.;
    const auto projection = union_ex(project_mesh(mesh.its, transform, [] {}));
    if (projection.size() != 1 || projection.front().holes.size() > 128)
        return result;
    const double length = target.at("length_mm"), width = target.at("width_mm");
    const double tolerance = std::min(0.1, width * 0.1);
    const CutProfile profile{target.at("kind") != "window", length / 2., width / 2., tolerance / 2.};
    size_t matches = 0;
    for (const Polygon& hole : projection.front().holes) {
        if (hole.points.size() < 3)
            return result;
        Vec2d u(1., 0.);
        if (length != width || !profile.rounded) {
            const MinAreaBoundigBox frame(hole);
            u = frame.axis().cast<double>();
            if (u.squaredNorm() == 0.)
                return result;
            u.normalize();
        }
        Vec2d v(-u.y(), u.x());
        Vec2d lo = Vec2d::Constant(std::numeric_limits<double>::max()), hi = -lo;
        const auto local = [&](const Point& point) {
            const Vec2d p = unscale(point);
            return Vec2d(u.dot(p), v.dot(p));
        };
        for (const auto& point : hole.points) {
            const Vec2d p = local(point);
            lo = lo.cwiseMin(p);
            hi = hi.cwiseMax(p);
        }
        const Vec2d center = (lo + hi) / 2., size = hi - lo;
        const bool swap = size.x() < size.y();
        const auto relative = [&](const Point& point) {
            const Vec2d p = local(point) - center;
            return swap ? Vec2d(p.y(), p.x()) : p;
        };
        bool fits = std::abs(size.maxCoeff() - length) <= tolerance && std::abs(size.minCoeff() - width) <= tolerance;
        Vec2d previous = relative(hole.points.back());
        for (const auto& point : hole.points) {
            const Vec2d p = relative(point);
            fits = fits && profile.contains(p) && profile.clear(previous, p);
            previous = p;
        }
        if (fits)
            ++matches;
        if (result["openings"].size() < MAX_ISSUES) {
            const Vec2d xy = center.x() * u + center.y() * v;
            result["openings"].push_back({{"center_mm", {xy.x(), xy.y()}}, {"width_mm", size.minCoeff()},
                                          {"length_mm", size.maxCoeff()}, {"matched", fits}});
        }
    }
    result["matched"] = matches;
    result["status"] = matches >= target.at("minimum_count").get<size_t>() ? "passed" : "failed";
    return result;
}

// Compare the outer wall of one shell with the inner wall of the other.
// Both an over-cap and an inset lip are possible. An inferred seated pose
// is a diagnostic only, never a substitute for explicit assembly checks.
json sample_wall_clearance(const TriangleMesh& body, const TriangleMesh& lid, double gap)
{
    json result = {{"status", "unverified"}, {"requested_mm", gap},
                   {"assumption", "Centered, aligned XY walls. Lid seated flush on body rim. Samples on both centerlines."}};
    FeatureBudget budget;
    struct Shell
    {
        Vec3d center;
        double rim, floor, sign;
        double span() const { return std::abs(rim - floor); }
    };
    auto shell = [&](const TriangleMesh& mesh) -> std::optional<Shell> {
        const auto bounds = mesh.bounding_box();
        const Vec3d center = bounds.center();
        const auto cap = axis_hits(mesh.its, 2, center, budget);
        if (!cap || cap->size() != 2)
            return {};
        const bool bottom = std::abs(cap->front() - bounds.min.z()) < 1e-4;
        const bool top = std::abs(cap->back() - bounds.max.z()) < 1e-4;
        if (top == bottom)
            return {};
        return bottom ? Shell{center, bounds.max.z(), cap->back(), 1.} : Shell{center, bounds.min.z(), cap->front(), -1.};
    };
    try {
        const auto a = shell(body), b = shell(lid);
        if (!a || !b || b->span() <= 0. || b->span() >= a->span())
            return result;
        std::array<double, 4> gaps;
        gaps.fill(std::numeric_limits<double>::max());
        constexpr size_t stations = 48;
        // Sample each side in the same local frame. Opposite opening
        // directions need no rotation. Otherwise turn the lid about X.
        for (size_t s = 0; s < stations; ++s) {
            const double d = b->span() * (s + .5) / stations;
            Vec3d p = a->center, q = b->center;
            p.z() = a->rim - a->sign * d;
            q.z() = b->floor + b->sign * d;
            for (int axis : {0, 1}) {
                const auto x = axis_hits(body.its, axis, p, budget), y = axis_hits(lid.its, axis, q, budget);
                if (!x || !y || x->size() != 4 || y->size() != 4)
                    return result;
                for (int side : {0, 1}) {
                    const int other = axis == 1 && a->sign == b->sign ? 1 - side : side;
                    const auto radii = [](const std::vector<double>& hits, double origin, int s) {
                        return s == 0 ? Vec2d(origin - hits[1], origin - hits[0]) : Vec2d(hits[2] - origin, hits[3] - origin);
                    };
                    const Vec2d u = radii(*x, p[axis], side), v = radii(*y, q[axis], other);
                    if (u.x() <= 0. || v.x() <= 0.)
                        return result;
                    auto& distance = gaps[2 * axis + side];
                    distance = std::min(distance, std::max(u.x() - v.y(), v.x() - u.y()));
                }
            }
        }
        result["minimum_each_side_mm"] = gaps;
        result["stations"] = stations;
        result["status"] = std::all_of(gaps.begin(), gaps.end(), [gap](double g) {
            return std::abs(g - gap) <= std::min(0.05, 0.2 * gap) + 1e-6;
        }) ? "matches_samples" : "review";
    } catch (const FeatureLimit&) {
        result["reason"] = "Sampling budget exceeded.";
    }
    return result;
}

json design_part_schema()
{
    auto triple_schema = [](double lo, double hi) {
        return json{{"type", "array"}, {"minItems", 3}, {"maxItems", 3},
                    {"items", {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}}};
    };
    const json tolerance = {{"type", "number"}, {"minimum", 0}, {"maximum", 10},
                            {"description", "Absolute +/- tolerance in mm. A hole can override the part tolerance (default 0.2)."}};
    const json diameter = {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", MAX_MM}};
    const json hole = {
        {"type", "object"}, {"additionalProperties", false}, {"required", {"center_mm", "axis", "diameter_mm"}},
        {"description", "Straight through opening. diameter_mm is the centered clear diameter; optional nominal_mm is the screw diameter."},
        {"properties", {{"center_mm", triple_schema(-MAX_POSITION, MAX_POSITION)},
                        {"axis", {{"type", "string"}, {"enum", {"x", "y", "z"}}}},
                        {"diameter_mm", diameter}, {"nominal_mm", diameter}, {"tolerance_mm", tolerance},
                        {"paired", {{"type", "boolean"}, {"description", "Require two separate ears on this pin axis."}}}}}};
    const json axis = {{"type", "string"}, {"enum", {"x", "y", "z"}}};
    const json bands = {{"type", "array"}, {"minItems", 2}, {"maxItems", MAX_BANDS}, {"items", diameter}};
    const json feature = {
        {"type", "object"}, {"additionalProperties", false}, {"required", {"kind", "axis"}},
        {"description", "Cylinder: OUTSIDE diameter_mm over optional length_mm. Bore: clear diameter_mm through the part, "
                        "default centered. Do not duplicate holes. Pocket: blind diameter_mm and depth_mm from side (max by "
                        "default). Both default to part center. Gap: width_mm through free center_mm or infer a seat (up defaults to z). "
                        "Steps or shaft: lengths_mm from axis min to max, with heights_mm above base (up z) or outside diameters_mm. "
                        "Window (rectangle) or slot (round ends): axis normal, along points down total length_mm, width_mm across. "
                        "Through unless depth_mm given. Clip: cable along axis, mouth toward positive along, diameter_mm cable, "
                        "width_mm mouth, optional wall_mm. Default tolerance is the smaller of 0.1 mm and part tolerance."},
        {"properties", {{"kind", {{"type", "string"}, {"enum", {"cylinder", "bore", "pocket", "gap", "steps", "shaft", "window", "slot", "clip"}}}},
                        {"axis", axis}, {"up", axis}, {"along", axis},
                        {"paired", {{"type", "boolean"}, {"description", "Bore only. Require two separated walls."}}},
                        {"lengths_mm", bands}, {"heights_mm", bands}, {"diameters_mm", bands},
                        {"center_mm", triple_schema(-MAX_POSITION, MAX_POSITION)}, {"diameter_mm", diameter}, {"depth_mm", diameter},
                        {"width_mm", diameter}, {"wall_mm", diameter}, {"length_mm", diameter},
                        {"side", {{"type", "string"}, {"enum", {"min", "max"}}}},
                        {"tolerance_mm", {{"type", "number"}, {"minimum", 0}, {"maximum", 10}}}}}};
    return {{"type", "object"}, {"additionalProperties", false}, {"required", {"part"}},
            {"description", "Program XYZ before placement. size_mm includes all protrusions. body_size_mm measures between "
                            "dominant flat outer faces before relief. Zero skips an axis."},
            {"properties", {{"part", {{"type", "string"}, {"maxLength", 32}, {"pattern", "^[a-z0-9_]*$"},
                                      {"description", "A part name (never all), or empty for a single unnamed part."}}},
                            {"size_mm", triple_schema(0., MAX_MM)}, {"body_size_mm", triple_schema(0., MAX_MM)},
                            {"tolerance_mm", tolerance},
                            {"solids", {{"type", "integer"}, {"minimum", 1}, {"maximum", 64}, {"description", "Expected solids, default 1."}}},
                            {"holes", {{"type", "array"}, {"maxItems", MAX_HOLES}, {"items", hole}}},
                            {"features", {{"type", "array"}, {"maxItems", MAX_DESIGN_FEATURES}, {"items", feature}}}}}};
}

DesignPartSpec parse_design_part_spec(const json& value)
{
    fields(value, "part check", {"part", "size_mm", "body_size_mm", "solids", "holes", "features", "tolerance_mm"});
    DesignPartSpec spec;
    if (!value.contains("part") || !value.at("part").is_string())
        throw std::runtime_error("Specify part, an empty string for a single unnamed solid.");
    spec.part = value.at("part").get<std::string>();
    if (spec.part == "all" || spec.part.size() > 32 || spec.part.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
        throw std::runtime_error("Use the generated part name (a-z, 0-9, underscore), or an empty string for a single unnamed part.");
    if (value.contains("size_mm"))
        spec.size_mm = triple(value.at("size_mm"), "size_mm", 0., MAX_MM);
    if (value.contains("body_size_mm"))
        spec.body_size_mm = triple(value.at("body_size_mm"), "body_size_mm", 0., MAX_MM);
    if (value.contains("tolerance_mm"))
        spec.tolerance_mm = number(value.at("tolerance_mm"), "tolerance_mm", 0., 10.);
    if (value.contains("solids")) {
        if (!value.at("solids").is_number_integer())
            throw std::runtime_error("solids must be an integer from 1 to 64.");
        spec.solids = size_t(number(value.at("solids"), "solids", 1., 64.));
    }
    if (value.contains("holes")) {
        const auto& holes = value.at("holes");
        if (!holes.is_array() || holes.size() > MAX_HOLES)
            throw std::runtime_error("holes must be an array of up to 16 through openings.");
        for (size_t i = 0; i < holes.size(); ++i) {
            const auto& h = holes[i];
            const std::string path = "holes[" + std::to_string(i) + "]";
            fields(h, path, {"axis", "center_mm", "diameter_mm", "nominal_mm", "tolerance_mm", "paired"});
            if (!h.contains("axis") || (h.at("axis") != "x" && h.at("axis") != "y" && h.at("axis") != "z"))
                throw std::runtime_error(path + ".axis must be x, y or z.");
            if (!h.contains("center_mm") || !h.contains("diameter_mm"))
                throw std::runtime_error(path + " requires center_mm and diameter_mm.");
            DesignHole hole;
            if (h.contains("paired") && !h.at("paired").is_boolean())
                throw std::runtime_error(path + ".paired must be a boolean.");
            hole.paired = h.value("paired", false);
            hole.axis = h.at("axis").get<std::string>()[0];
            hole.center_mm = triple(h.at("center_mm"), path + ".center_mm", -MAX_POSITION, MAX_POSITION);
            hole.diameter_mm = number(h.at("diameter_mm"), path + ".diameter_mm", 0., MAX_MM);
            if (h.contains("nominal_mm"))
                hole.nominal_mm = number(h.at("nominal_mm"), path + ".nominal_mm", 0., MAX_MM);
            if (hole.diameter_mm <= 0. || (h.contains("nominal_mm") && hole.nominal_mm <= 0.))
                throw std::runtime_error(path + " diameters must be positive.");
            if (h.contains("tolerance_mm"))
                hole.tolerance_mm = number(h.at("tolerance_mm"), path + ".tolerance_mm", 0., 10.);
            spec.holes.push_back(hole);
        }
    }
    if (value.contains("features")) {
        const auto& features = value.at("features");
        if (!features.is_array() || features.size() > MAX_DESIGN_FEATURES)
            throw std::runtime_error("features must be an array of up to 8 geometric checks.");
        for (size_t i = 0; i < features.size(); ++i)
            spec.features.push_back(parse_feature(features[i], "features[" + std::to_string(i) + "]"));
    }
    return spec;
}

DesignCheck check_design_part(const TriangleMesh& mesh, const DesignPartSpec& spec)
{
    Report result(spec);
    Bounds bounds;
    size_t solids = 0;
    if (!topology(mesh.its, bounds, solids, result))
        return result.finish(false);
    if (solids != spec.solids)
        result.issue("solid_count", "Join disconnected features or separate the intended parts.",
                     {{"expected", spec.solids}, {"measured", solids}}, 30.);
    for (int axis = 0; axis < 3; ++axis) {
        const double target = spec.size_mm[axis], measured = bounds.high[axis] - bounds.low[axis];
        const double delta = measured - target;
        if (target > 0. && std::abs(delta) > spec.tolerance_mm + 1e-6)
            result.issue("size_mismatch", "Adjust the overall extent on this axis, including protrusions.",
                         {{"axis", std::string(1, char('x' + axis))}, {"expected_mm", target}, {"measured_mm", measured},
                          {"delta_mm", delta}, {"tolerance_mm", spec.tolerance_mm}, {"min_mm", bounds.low[axis]}, {"max_mm", bounds.high[axis]}},
                         5. + 20. * std::min(1., std::abs(delta) / target));
    }
    if (spec.body_size_mm.maxCoeff() > 0.) {
        const auto walls = body_bounds(mesh.its, bounds, spec.body_size_mm);
        auto& body = result.data["body_size_mm"] = json::array({nullptr, nullptr, nullptr});
        for (int axis = 0; axis < 3; ++axis) {
            const double target = spec.body_size_mm[axis];
            if (target <= 0.)
                continue;
            const bool measured = walls.low[axis] < walls.high[axis];
            if (measured)
                body[axis] = walls.high[axis] - walls.low[axis];
            if (!measured || std::abs(walls.high[axis] - walls.low[axis] - target) > spec.tolerance_mm + 1e-6)
                result.issue(measured ? "body_size_mismatch" : "body_unmeasurable",
                             measured ? "Adjust the body between its main faces. Keep the raised details separate." :
                                    "Could not identify two dominant flat outer faces on this axis.",
                             {{"axis", std::string(1, char('x' + axis))}, {"expected_mm", target}, {"measured_mm", body[axis]},
                              {"overall_mm", bounds.high[axis] - bounds.low[axis]}, {"tolerance_mm", spec.tolerance_mm}}, 20.);
        }
    }
    FeatureBudget budget;
    for (size_t i = 0; i < spec.holes.size(); ++i) {
        const auto& hole = spec.holes[i];
        if (hole.axis < 'x' || hole.axis > 'z' || !hole.center_mm.allFinite() || !(hole.diameter_mm > 0.))
            throw std::runtime_error("Invalid through-hole specification.");
        hole_check(mesh.its, bounds, hole, i, spec.tolerance_mm, budget, result);
    }
    if (spec.features.size() > MAX_DESIGN_FEATURES)
        throw std::runtime_error("Specify at most eight geometric checks per part.");
    for (size_t i = 0; i < spec.features.size(); ++i)
        feature_check(mesh.its, bounds, spec.features[i], i, spec.tolerance_mm, budget, result);
    return result.finish(true);
}

json design_assembly_schema()
{
    const json vector = {{"type", "array"}, {"minItems", 3}, {"maxItems", 3},
                         {"items", {{"type", "number"}, {"minimum", -MAX_POSITION}, {"maximum", MAX_POSITION}}}};
    const json name = {{"type", "string"}, {"minLength", 1}, {"maxLength", 32}, {"pattern", "^[a-z0-9_]+$"}};
    const json placement = {{"type", "object"}, {"additionalProperties", false}, {"required", {"part"}},
                            {"description", "Rotate about program origin X, then Y, then Z in degrees. Translate last in world mm."},
                            {"properties", {{"part", name}, {"translate_mm", vector}, {"rotate_deg", vector}}}};
    const json pair = {
        {"type", "object"}, {"additionalProperties", false}, {"required", {"a", "b"}},
        {"description", "Check seated clearance. Optional insert_from_mm moves a from that offset to seated against all parts. "
                        "allow_engagement permits a to interfere with b only at intermediate samples, never when seated."},
        {"properties", {{"a", name}, {"b", name}, {"min_clearance_mm", {{"type", "number"}, {"minimum", 0}, {"maximum", MAX_MM}}},
                        {"insert_from_mm", vector}, {"samples", {{"type", "integer"}, {"minimum", 2}, {"maximum", 16}}},
                        {"allow_engagement", {{"type", "boolean"}}}}}};
    return {{"type", "object"}, {"additionalProperties", false}, {"required", {"placements"}},
            {"description", "Place every named part once. Check all seated pairs for overlap. Declare at most one path per moving part."},
            {"properties", {{"placements", {{"type", "array"}, {"minItems", 2}, {"maxItems", 8}, {"items", placement}}},
                            {"pairs", {{"type", "array"}, {"maxItems", 28}, {"items", pair}}}}}};
}

DesignAssemblySpec parse_design_assembly_spec(const json& value)
{
    fields(value, "assembly", {"placements", "pairs"});
    if (!value.contains("placements") || !value.at("placements").is_array() ||
        value.at("placements").size() < 2 || value.at("placements").size() > 8)
        throw std::runtime_error("assembly.placements must place 2 to 8 parts.");
    DesignAssemblySpec spec;
    std::set<std::string> names, moving;
    for (const auto& item : value.at("placements")) {
        fields(item, "assembly placement", {"part", "rotate_deg", "translate_mm"});
        if (!item.contains("part"))
            throw std::runtime_error("Each assembly placement requires a part name.");
        DesignPlacement pose;
        pose.part = parse_design_part_spec({{"part", item.at("part")}}).part;
        if (pose.part.empty() || !names.insert(pose.part).second)
            throw std::runtime_error("Each assembly part must have a distinct nonempty name.");
        if (item.contains("rotate_deg"))
            pose.rotate_deg = triple(item.at("rotate_deg"), "rotate_deg", -MAX_POSITION, MAX_POSITION);
        if (item.contains("translate_mm"))
            pose.translate_mm = triple(item.at("translate_mm"), "translate_mm", -MAX_POSITION, MAX_POSITION);
        spec.placements.push_back(pose);
    }
    if (!value.contains("pairs"))
        return spec;
    const auto& pairs = value.at("pairs");
    if (!pairs.is_array() || pairs.size() > 28)
        throw std::runtime_error("assembly.pairs must be an array of up to 28 pairs.");
    std::set<std::pair<std::string, std::string>> known;
    for (const auto& item : pairs) {
        fields(item, "assembly pair", {"a", "b", "min_clearance_mm", "insert_from_mm", "samples", "allow_engagement"});
        if (!item.contains("a") || !item.at("a").is_string() || !item.contains("b") || !item.at("b").is_string())
            throw std::runtime_error("Each assembly pair requires part names a and b.");
        DesignPair pair;
        pair.a = item.at("a").get<std::string>();
        pair.b = item.at("b").get<std::string>();
        if (pair.a == pair.b || !names.count(pair.a) || !names.count(pair.b) || !known.emplace(std::minmax(pair.a, pair.b)).second)
            throw std::runtime_error("Name two different placed parts in each pair and check each pair only once.");
        if (item.contains("min_clearance_mm"))
            pair.min_clearance_mm = number(item.at("min_clearance_mm"), "min_clearance_mm", 0., MAX_MM);
        if (item.contains("insert_from_mm")) {
            pair.insert_from_mm = triple(item.at("insert_from_mm"), "insert_from_mm", -MAX_POSITION, MAX_POSITION);
            if (pair.insert_from_mm->squaredNorm() == 0. || !moving.insert(pair.a).second)
                throw std::runtime_error("Specify one nonzero insertion offset for a moving part.");
        } else if (item.contains("samples") || item.contains("allow_engagement"))
            throw std::runtime_error("samples and allow_engagement require insert_from_mm.");
        if (item.contains("samples")) {
            if (!item.at("samples").is_number_integer())
                throw std::runtime_error("samples must be an integer from 2 to 16.");
            pair.samples = size_t(number(item.at("samples"), "samples", 2., 16.));
        }
        if (item.contains("allow_engagement")) {
            if (!item.at("allow_engagement").is_boolean())
                throw std::runtime_error("allow_engagement must be a boolean.");
            pair.allow_engagement = item.at("allow_engagement").get<bool>();
        }
        spec.pairs.push_back(std::move(pair));
    }
    return spec;
}

std::map<std::string, Transform3d> design_assembly_poses(const DesignAssemblySpec& spec)
{
    std::map<std::string, Transform3d> poses;
    for (const auto& pose : spec.placements) {
        const Vec3d angle = (PI / 180.) * pose.rotate_deg;
        Transform3d transform = Transform3d::Identity();
        transform.linear() = (Eigen::AngleAxisd(angle.z(), Vec3d::UnitZ()) * Eigen::AngleAxisd(angle.y(), Vec3d::UnitY()) *
                              Eigen::AngleAxisd(angle.x(), Vec3d::UnitX())).toRotationMatrix();
        transform.translation() = pose.translate_mm;
        poses.emplace(pose.part, transform);
    }
    return poses;
}

namespace {
using AssemblyTree = AABBTreeIndirect::Tree<3, double>;
using FacePoints = std::array<Vec3d, 3>;
constexpr double CONTACT_MM = 1e-6;
constexpr size_t MAX_ASSEMBLY_FACES = 40000;

struct AssemblyMesh
{
    const indexed_triangle_set& mesh;
    std::vector<Vec3d>          vertices;
    AssemblyTree                tree;

    AssemblyMesh(const indexed_triangle_set& source, const Transform3d& pose) : mesh(source)
    {
        vertices.reserve(mesh.vertices.size());
        for (const auto& p : mesh.vertices)
            vertices.emplace_back(pose * p.cast<double>());
        tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(vertices, mesh.indices);
    }

    FacePoints face(size_t i) const
    {
        const auto& f = mesh.indices[i];
        return {vertices[f[0]], vertices[f[1]], vertices[f[2]]};
    }

    // Only called for points away from the surface. The first face reached
    // from inside a closed, consistently oriented solid faces along the ray.
    bool contains(const Vec3d& p) const
    {
        if (!tree.node(0).bbox.contains(p))
            return false;
        const Vec3d dir = Vec3d(1., 0.417923, 0.683609).normalized();
        igl::Hit hit{-1, -1, 0.f, 0.f, std::numeric_limits<float>::infinity()};
        if (!AABBTreeIndirect::intersect_ray_first_hit(vertices, mesh.indices, tree, p, dir, hit, 1e-10))
            return false;
        const auto f = face(size_t(hit.id));
        return (f[1] - f[0]).cross(f[2] - f[0]).dot(dir) > 0.;
    }
};

struct AssemblyLimit {};
struct WorkBudget
{
    size_t probes = 0, pairs = 0;
    void probe()
    {
        if (++probes > 1000000)
            throw AssemblyLimit{};
    }
    void pair()
    {
        if (++pairs > 4000000)
            throw AssemblyLimit{};
    }
};

struct Separation
{
    double distance2 = std::numeric_limits<double>::max();
    Vec3d  location = Vec3d::Zero();
    bool   collision = false;

    void nearer(const Vec3d& a, const Vec3d& b)
    {
        const double d2 = (a - b).squaredNorm();
        if (d2 < distance2) {
            distance2 = d2;
            location = 0.5 * (a + b);
        }
    }

    void overlap(const Vec3d& point)
    {
        collision = true;
        distance2 = 0.;
        location = point;
    }
};

// The line common to the two planes cuts the interior of a triangle in
// an interval. A shared endpoint alone is contact, not a penetration.
bool cut_interval(const FacePoints& f, const Vec3d& point, const Vec3d& normal, const Vec3d& line, Vec3d& first, Vec3d& last)
{
    const Vec3d d(normal.dot(f[0] - point), normal.dot(f[1] - point), normal.dot(f[2] - point));
    if (d.minCoeff() >= -CONTACT_MM || d.maxCoeff() <= CONTACT_MM)
        return false;
    bool found = false;
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3;
        if ((d[i] < 0.) != (d[j] < 0.)) {
            (found ? last : first) = f[i] + (d[i] / (d[i] - d[j])) * (f[j] - f[i]);
            found = true;
        }
    }
    if (line.dot(first) > line.dot(last))
        std::swap(first, last);
    return true;
}

bool same_side_overlap(const FacePoints& a, const FacePoints& b, const Vec3d& normal)
{
    // Coplanar faces pointing the same way bound solid on the same side.
    // The projected triangles must share area, not just an edge.
    for (int j = 0; j < 3; ++j) {
        const Vec3d in = normal.cross(a[(j + 1) % 3] - a[j]).normalized();
        if (std::none_of(b.begin(), b.end(), [&](const Vec3d& p) { return in.dot(p - a[j]) > CONTACT_MM; }))
            return false;
    }
    return true;
}

void face_separation(const FacePoints& a, const FacePoints& b, Separation& result)
{
    const Vec3d na = (a[1] - a[0]).cross(a[2] - a[0]).normalized();
    const Vec3d nb = (b[1] - b[0]).cross(b[2] - b[0]).normalized();
    const Vec3d line = na.cross(nb);
    if (line.squaredNorm() < 1e-20) {
        if (na.dot(nb) > 0. && std::abs(na.dot(a[0] - b[0])) <= CONTACT_MM &&
            same_side_overlap(a, b, na) && same_side_overlap(b, a, nb)) {
            result.overlap((a[0] + a[1] + a[2]) / 3.);
            return;
        }
    } else {
        const Vec3d direction = line.normalized();
        Vec3d a0, a1, b0, b1;
        if (cut_interval(a, b[0], nb, direction, a0, a1) && cut_interval(b, a[0], na, direction, b0, b1)) {
            const Vec3d& start = direction.dot(a0) > direction.dot(b0) ? a0 : b0;
            const Vec3d& end   = direction.dot(a1) < direction.dot(b1) ? a1 : b1;
            if (direction.dot(end - start) > CONTACT_MM) {
                result.overlap((start + end) / 2.);
                return;
            }
        }
    }

    // Vertex-to-face distances were checked against the tree. Only interior
    // edge-to-edge minima remain. Parallel edges attain their minimum at an end.
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const Vec3d u = a[(i + 1) % 3] - a[i], v = b[(j + 1) % 3] - b[j], w = a[i] - b[j];
            const double uu = u.dot(u), uv = u.dot(v), vv = v.dot(v), uw = u.dot(w), vw = v.dot(w);
            const double det = uu * vv - uv * uv;
            if (det <= 0.)
                continue;
            const double s = (uv * vw - vv * uw) / det, t = (uu * vw - uv * uw) / det;
            if (s > 0. && s < 1. && t > 0. && t < 1.)
                result.nearer(a[i] + s * u, b[j] + t * v);
        }
}

double box_gap2(const AssemblyTree::BoundingBox& a, const AssemblyTree::BoundingBox& b)
{
    return (a.min() - b.max()).cwiseMax(b.min() - a.max()).cwiseMax(0.).squaredNorm();
}

Separation separation(const AssemblyMesh& a, const AssemblyMesh& b, const Vec3d& offset, WorkBudget& budget, bool insertion)
{
    Separation result;
    auto bounds = a.tree.node(0).bbox;
    bounds.translate(offset);
    const double gap2 = box_gap2(bounds, b.tree.node(0).bbox);
    if (insertion && gap2 > CONTACT_MM * CONTACT_MM)
        return result;
    auto probe = [&](const AssemblyMesh& from, const AssemblyMesh& other, const Vec3d& shift, const Vec3d& other_shift) {
        for (const auto& v : from.vertices) {
            budget.probe();
            const Vec3d p = v + shift - other_shift;
            Vec3d closest;
            size_t face = 0;
            const double d2 = AABBTreeIndirect::squared_distance_to_indexed_triangle_set(
                other.vertices, other.mesh.indices, other.tree, p, face, closest);
            if (d2 > CONTACT_MM * CONTACT_MM && other.contains(p)) {
                result.overlap(p + other_shift);
                return;
            }
            result.nearer(p + other_shift, closest + other_shift);
        }
    };
    probe(a, b, offset, Vec3d::Zero());
    if (!result.collision)
        probe(b, a, Vec3d::Zero(), offset);
    if (result.collision || (gap2 > CONTACT_MM * CONTACT_MM && result.distance2 <= gap2))
        return result;
    for (size_t i = 0; i < a.mesh.indices.size(); ++i) {
        auto triangle = a.face(i);
        AssemblyTree::BoundingBox box;
        for (auto& vertex : triangle) {
            vertex += offset;
            box.extend(vertex);
        }
        AABBTreeIndirect::traverse(b.tree,
            [&](const AssemblyTree::Node& node) {
                return box_gap2(box, node.bbox) <= std::max(result.distance2, CONTACT_MM * CONTACT_MM);
            },
            [&](const AssemblyTree::Node& node) {
                budget.pair();
                face_separation(triangle, b.face(node.idx), result);
                return !result.collision;
            });
        if (result.collision)
            break;
    }
    return result;
}
} // namespace

DesignCheck check_design_assembly(const std::map<std::string, const TriangleMesh*>& parts, const DesignAssemblySpec& spec)
{
    Report result(DesignPartSpec{});
    result.data = {{"issues", json::array()}, {"pairs", json::array()}, {"paths", json::array()}, {"checked", false},
                   {"scope", "Rigid mesh clearances at seated poses and discrete insertion samples. No force or flex simulation."}};
    const auto poses = design_assembly_poses(spec);
    if (poses.size() != spec.placements.size() || parts.size() != poses.size() || parts.size() < 2 || parts.size() > 8) {
        result.issue("assembly_members", "Place each generated part once.", {{"placed", poses.size()}, {"generated", parts.size()}}, 0.);
        return result.finish(false);
    }
    std::map<std::string, AssemblyMesh> meshes;
    size_t faces = 0;
    for (const auto& [name, pose] : poses) {
        const auto it = parts.find(name);
        if (it == parts.end() || !it->second || !pose.matrix().allFinite()) {
            result.issue("assembly_part", "Supply the named mesh and a finite pose.", {{"part", name}}, 0.);
            return result.finish(false);
        }
        const auto& mesh = it->second->its;
        faces += mesh.indices.size();
        if (faces > MAX_ASSEMBLY_FACES || mesh.vertices.size() > 3 * MAX_ASSEMBLY_FACES) {
            result.issue("assembly_too_large", "Reduce tessellation to check the assembled geometry.",
                         {{"limit_triangles", MAX_ASSEMBLY_FACES}, {"triangles_so_far", faces}}, 0.);
            return result.finish(false);
        }
        Report validation(DesignPartSpec{});
        Bounds bounds;
        size_t solids = 0;
        if (!topology(mesh, bounds, solids, validation)) {
            result.issue("assembly_mesh", "Repair this mesh before checking the assembly.",
                         {{"part", name}, {"problem", validation.data["issues"][0]}}, 0.);
            return result.finish(false);
        }
        meshes.try_emplace(name, mesh, pose);
    }
    for (const auto& pair : spec.pairs)
        if (!meshes.count(pair.a) || !meshes.count(pair.b) || pair.a == pair.b || pair.samples < 2 || pair.samples > 16) {
            result.issue("assembly_pair", "Use two different placed parts and 2 to 16 insertion samples.",
                         {{"a", pair.a}, {"b", pair.b}}, 0.);
            return result.finish(false);
        }

    WorkBudget budget;
    try {
        for (auto a = meshes.begin(); a != meshes.end(); ++a)
            for (auto b = std::next(a); b != meshes.end(); ++b) {
                double required = 0.;
                for (const auto& pair : spec.pairs)
                    if ((pair.a == a->first && pair.b == b->first) || (pair.b == a->first && pair.a == b->first))
                        required = pair.min_clearance_mm;
                const auto fit = separation(a->second, b->second, Vec3d::Zero(), budget, false);
                const double distance = std::sqrt(fit.distance2);
                json detail = {{"a", a->first}, {"b", b->first}, {"collision", fit.collision}, {"at_mm", xyz(fit.location)},
                               {"min_clearance_mm", required}, {"measured_mm", distance}};
                result.data["pairs"].push_back(detail);
                if (fit.collision)
                    result.issue("seated_collision", "Change the mating surfaces or final pose to remove material overlap.", detail, 40.);
                else if (distance + CONTACT_MM < required)
                    result.issue("assembly_clearance", "Increase the smallest seated gap to the requested clearance.", detail, 20.);
            }

        // Test the starting pose and evenly spaced intermediate positions.
        // Seating is always checked separately, including declared snap fits.
        for (const auto& pair : spec.pairs) {
            if (!pair.insert_from_mm)
                continue;
            json path = {{"moving", pair.a}, {"towards", pair.b}, {"samples", pair.samples}, {"from_mm", xyz(*pair.insert_from_mm)},
                         {"allow_engagement", pair.allow_engagement}, {"engagement_samples", 0}, {"blocked_samples", 0}};
            size_t blocked = 0, engagement = 0;
            for (size_t step = 0; step < pair.samples; ++step) {
                const Vec3d offset = (1. - double(step) / double(pair.samples)) * *pair.insert_from_mm;
                bool obstructed = false;
                for (const auto& [name, other] : meshes) {
                    if (name == pair.a)
                        continue;
                    const auto hit = separation(meshes.at(pair.a), other, offset, budget, true);
                    if (!hit.collision)
                        continue;
                    if (pair.allow_engagement && step != 0 && name == pair.b) {
                        ++engagement;
                        continue;
                    }
                    if (blocked == 0 && !obstructed)
                        result.issue("insertion_blocked", "Clear the insertion path or revise its starting offset.",
                                     {{"moving", pair.a}, {"obstacle", name}, {"sample", step}, {"offset_mm", xyz(offset)},
                                      {"at_mm", xyz(hit.location)}}, 30.);
                    obstructed = true;
                }
                blocked += obstructed;
            }
            path["engagement_samples"] = engagement;
            path["blocked_samples"] = blocked;
            result.data["paths"].push_back(std::move(path));
        }
    } catch (const AssemblyLimit&) {
        result.issue("assembly_inconclusive", "Reduce mesh detail or the number of insertion samples and check again.",
                     {{"vertex_queries", budget.probes}, {"triangle_pairs", budget.pairs}}, 0.);
        return result.finish(false);
    }
    result.data["checked"] = true;
    return result.finish(true);
}

} // namespace Slic3r::AIPrintAssistant
