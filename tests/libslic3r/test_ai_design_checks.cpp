#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/AIDesignChecks.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include <cmath>
#include <limits>

using namespace Slic3r;
namespace AI = Slic3r::AIPrintAssistant;
using json   = nlohmann::json;
using Catch::Matchers::WithinAbs;

TEST_CASE("Design part declarations are bounded and use explicit units", "[AIPrintAssistant][fast]")
{
    json value = {{"part", "base"}, {"size_mm", {80, 60, 0}}, {"tolerance_mm", 0.1}, {"solids", 2},
                  {"holes", json::array({{{"axis", "y"}, {"center_mm", {-1, 0, 3}}, {"diameter_mm", 4.5},
                                          {"nominal_mm", 4}, {"tolerance_mm", 0.05}}})}};
    const auto spec = AI::parse_design_part_spec(value);
    CHECK(spec.part == "base");
    CHECK(spec.solids == 2);
    CHECK(spec.size_mm.z() == 0.);
    REQUIRE(spec.holes.size() == 1);
    CHECK(spec.holes[0].axis == 'y');
    CHECK(spec.holes[0].nominal_mm == 4.);
    CHECK(spec.holes[0].tolerance_mm.value() == 0.05);
    CHECK(AI::parse_design_part_spec({{"part", ""}}).solids == 1);
    CHECK(AI::design_part_schema()["properties"]["holes"]["maxItems"] == 16);
    for (const json& invalid : std::vector<json>{
             json::object(), {{"part", "all"}}, {{"part", "a b"}}, {{"part", ""}, {"length", 4}},
             {{"part", ""}, {"solids", 0}}, {{"part", ""}, {"solids", 1.5}}, {{"part", ""}, {"size_mm", {1, 2}}},
             {{"part", ""}, {"size_mm", {1, 2, -3}}}, {{"part", ""}, {"tolerance_mm", std::numeric_limits<double>::infinity()}}})
        CHECK_THROWS(AI::parse_design_part_spec(invalid));
    for (const auto& field : {"axis", "center_mm", "diameter_mm"}) {
        auto bad = value;
        bad["holes"][0].erase(field);
        CHECK_THROWS(AI::parse_design_part_spec(bad));
    }
    auto bad = value;
    bad["holes"][0]["axis"] = "xyz";
    CHECK_THROWS(AI::parse_design_part_spec(bad));
    value["holes"] = std::vector<json>(17, value["holes"][0]);
    CHECK_THROWS(AI::parse_design_part_spec(value));
}

TEST_CASE("Design checks measure the program mesh and rank dimensional repairs", "[AIPrintAssistant][fast]")
{
    const auto spec = AI::parse_design_part_spec({{"part", ""}, {"size_mm", {10, 0, 4}}, {"tolerance_mm", 0.25}});
    auto mesh = make_cube(10.25, 16, 4);
    mesh.translate(-20, -8, 3);
    const auto fit = AI::check_design_part(mesh, spec);
    REQUIRE(fit.passed);
    CHECK(fit.score == 100);
    CHECK(fit.report["size_mm"] == json::array({10.25, 16, 4}));
    const auto close = AI::check_design_part(make_cube(11, 12, 4), spec);
    const auto far = AI::check_design_part(make_cube(22, 12, 1), spec);
    CHECK_FALSE(close.passed);
    CHECK(close.score < fit.score);
    CHECK(far.score < close.score);
    const auto& issue = close.report["issues"][0];
    CHECK(issue["code"] == "size_mismatch");
    CHECK(issue["axis"] == "x");
    CHECK(issue["measured_mm"] == 11);
    CHECK(issue["delta_mm"] == 1);
    CHECK(issue["repair"].is_string());
}

TEST_CASE("Design checks reject damaged faces and open or reversed shells", "[AIPrintAssistant][fast]")
{
    auto mesh = make_cube(8, 8, 8);
    SECTION("empty") { mesh.clear(); }
    SECTION("out of range") { mesh.its.indices.front()[2] = 900; }
    SECTION("not finite") { mesh.its.vertices[0].x() = std::numeric_limits<float>::quiet_NaN(); }
    SECTION("degenerate") { mesh.its.vertices[0] = mesh.its.vertices[1]; }
    SECTION("open") { mesh.its.indices.pop_back(); }
    SECTION("nonmanifold") { mesh.its.indices.push_back(mesh.its.indices.front()); }
    SECTION("flipped face") { std::swap(mesh.its.indices[0][0], mesh.its.indices[0][1]); }
    SECTION("inside out") { its_flip_triangles(mesh.its); }
    const auto check = AI::check_design_part(mesh, {});
    CHECK_FALSE(check.passed);
    CHECK(check.score == 0);
    CHECK(check.report["mesh_valid"] == false);
    CHECK(check.report["issue_count"] == 1);
}

TEST_CASE("Design checks distinguish separate solids from a closed internal cavity", "[AIPrintAssistant][fast]")
{
    auto body = make_cube(12, 12, 12);
    auto small = make_cube(2, 2, 2);
    SECTION("Separate bodies")
    {
        small.translate(15, 2, 2);
        its_merge(body.its, small.its);
        auto result = AI::check_design_part(body, {});
        CHECK_FALSE(result.passed);
        CHECK(result.report["solids"] == 2);
        CHECK(result.report["issues"][0]["code"] == "solid_count");
        AI::DesignPartSpec spec;
        spec.solids = 2;
        CHECK(AI::check_design_part(body, spec).passed);
    }
    SECTION("Disconnected inside-out solid")
    {
        small.translate(15, 2, 2);
        its_flip_triangles(small.its);
        its_merge(body.its, small.its);
        const auto result = AI::check_design_part(body, {});
        CHECK_FALSE(result.passed);
        CHECK(result.report["issues"][0]["code"] == "inverted_shell");
    }
    SECTION("Inside wall")
    {
        small.translate(2, 2, 2);
        its_flip_triangles(small.its);
        its_merge(body.its, small.its);
        const auto result = AI::check_design_part(body, {});
        CHECK(result.passed);
        CHECK(result.report["solids"] == 1);
        CHECK_THAT(result.report["volume_mm3"].get<double>(), WithinAbs(1720., 1e-6));
    }
}

TEST_CASE("Through-hole checks measure the whole cylinder in design coordinates", "[AIPrintAssistant][fast]")
{
    // Major radius 6, tube radius 2. A 32-sided inner ring has inscribed diameter 8*cos(pi/32).
    const auto ring = make_torus(6, 2, PI / 16);
    AI::DesignPartSpec spec;
    spec.holes.push_back({Vec3d(20., -10., 4.), 'z', 8., 7.5});
    for (char axis : {'x', 'y', 'z'}) {
        auto mesh = ring;
        if (axis == 'x')
            mesh.rotate_y(float(PI / 2));
        if (axis == 'y')
            mesh.rotate_x(float(PI / 2));
        mesh.translate(20, -10, 4);
        spec.holes[0].axis = axis;
        const auto check = AI::check_design_part(mesh, spec);
        INFO(check.report.dump());
        REQUIRE(check.passed);
        CHECK_THAT(check.report["holes"][0]["measured_mm"].get<double>(), WithinAbs(8. * std::cos(PI / 32), 0.001));
    }
    auto& hole = spec.holes[0];
    // At Z=0 the parity ray goes through section vertices. Both faces sharing
    // an edge must agree on its cut even for a plane barely above or below it.
    for (double z : {0., -1e-18, 1e-18, -2., 2.}) {
        hole.center_mm = Vec3d(0., 0., z);
        const auto check = AI::check_design_part(ring, spec);
        INFO(check.report.dump());
        REQUIRE(check.passed);
        CHECK_THAT(check.report["holes"][0]["measured_mm"].get<double>(), WithinAbs(8. * std::cos(PI / 32), 0.001));
    }
    hole.center_mm = Vec3d::Zero();
    hole.nominal_mm = 8.;
    CHECK(AI::check_design_part(ring, spec).report["issues"][0]["code"] == "no_screw_clearance");
    hole.nominal_mm = 0.;
    hole.tolerance_mm = 0.01;
    CHECK(AI::check_design_part(ring, spec).report["issues"][0]["code"] == "hole_diameter");
    hole.tolerance_mm.reset();
    hole.center_mm.x() = 0.75;
    CHECK(AI::check_design_part(ring, spec).report["issues"][0]["code"] == "hole_diameter");
    hole.center_mm.x() = 25.;
    CHECK(AI::check_design_part(ring, spec).report["issues"][0]["code"] == "hole_outside");
}

TEST_CASE("A gap, blind end or thin obstruction cannot pass as a through-hole", "[AIPrintAssistant][fast]")
{
    AI::DesignPartSpec spec;
    spec.solids = 2;
    spec.holes.push_back({Vec3d::Zero(), 'z', 8.});
    SECTION("Gap between walls")
    {
        auto left = make_cube(2, 12, 4), right = left;
        left.translate(-6, -6, -2);
        right.translate(4, -6, -2);
        its_merge(left.its, right.its);
        const auto check = AI::check_design_part(left, spec);
        CHECK_FALSE(check.passed);
        CHECK(check.report["issues"][0]["code"] == "hole_not_enclosed");
    }
    SECTION("Obstruction away from the measurement plane")
    {
        auto ring = make_torus(6, 2, PI / 16);
        auto cap = make_cube(2, 2, 0.001);
        cap.translate(-1, -1, 1.37f);
        its_merge(ring.its, cap.its);
        const auto check = AI::check_design_part(ring, spec);
        CHECK_FALSE(check.passed);
        const auto& issue = check.report["issues"][0];
        CHECK(issue["code"] == "hole_blocked");
        CHECK_THAT(issue["at_mm"][2].get<double>(), WithinAbs(1.37, 0.002));
    }
    SECTION("Bounded feedback")
    {
        spec.solids = 1;
        spec.holes.resize(16, spec.holes.front());
        const auto check = AI::check_design_part(make_cube(8, 8, 8), spec);
        CHECK(check.report["issue_count"] == 16);
        CHECK(check.report["issues"].size() == 8);
    }
}

namespace {
AI::DesignPartSpec with_feature(const json& feature)
{
    return AI::parse_design_part_spec({{"part", ""}, {"features", json::array({feature})}});
}

// Join consecutive closed XY rings into one wall. Close the final ring
// back to the first for a through cut, or cap both for a blind pocket.
TriangleMesh ring_walls(indexed_triangle_set mesh, int sides, bool blind = false)
{
    const int count = int(mesh.vertices.size());
    for (int i = 0; i < count - (blind ? sides : 0); ++i) {
        const int next = (i + 1) % sides ? i + 1 : i + 1 - sides;
        mesh.indices.emplace_back(i, next, (next + sides) % count);
        mesh.indices.emplace_back(i, (next + sides) % count, (i + sides) % count);
    }
    if (blind) {
        const float floor = mesh.vertices.back().z();
        mesh.vertices.emplace_back(0.f, 0.f, 0.f);
        mesh.vertices.emplace_back(0.f, 0.f, floor);
        for (int j = 0; j < sides; ++j) {
            const int next = (j + 1) % sides;
            mesh.indices.emplace_back(count, next, j);
            mesh.indices.emplace_back(count + 1, count - sides + j, count - sides + next);
        }
    }
    return TriangleMesh(std::move(mesh));
}

// A solid turned from a radial profile. The last ring is the bottom of the
// blind pocket. The optional obstruction is between all three bore sections.
TriangleMesh pocket_mesh(int sides, bool lip = false)
{
    indexed_triangle_set mesh;
    std::vector<Vec2f> profile{{10.f, 0.f}, {10.f, 12.f}, {2.7f, 12.f}, {2.3f, 11.6f}};
    if (lip) {
        profile.emplace_back(2.3f, 7.50f);
        profile.emplace_back(1.9f, 7.49f);
        profile.emplace_back(2.3f, 7.48f);
    }
    profile.emplace_back(2.3f, 5.f);
    for (const auto& p : profile)
        for (int j = 0; j < sides; ++j) {
            const double a = 2. * PI * j / sides;
            mesh.vertices.emplace_back(float(p.x() * std::cos(a)), float(p.x() * std::sin(a)), p.y());
        }
    return ring_walls(std::move(mesh), sides, true);
}

TriangleMesh extrude_profile(const Vec2f (&profile)[8], const int (&caps)[6][3])
{
    indexed_triangle_set mesh;
    for (float x : {0.f, 6.f})
        for (const auto& p : profile)
            mesh.vertices.emplace_back(x, p.x(), p.y());
    for (int i = 0; i < 8; ++i) {
        const int j = (i + 1) % 8;
        mesh.indices.emplace_back(i, j, j + 8);
        mesh.indices.emplace_back(i, j + 8, i + 8);
    }
    for (const auto& tri : caps) {
        mesh.indices.emplace_back(tri[0], tri[2], tri[1]);
        mesh.indices.emplace_back(tri[0] + 8, tri[1] + 8, tri[2] + 8);
    }
    return TriangleMesh(std::move(mesh));
}

// A stop, a horizontal floor and a sloping back support extruded along X.
TriangleMesh cradle_mesh(float width)
{
    const float back = 5.f + width;
    return extrude_profile({{0.f, 0.f}, {back + 34, 0.f}, {back + 34, 78.f}, {back + 30, 78.f},
                            {back, 7.f}, {5.f, 7.f}, {5.f, 20.f}, {0.f, 20.f}},
                           {{0, 1, 4}, {0, 4, 5}, {1, 2, 4}, {2, 3, 4}, {0, 5, 7}, {5, 6, 7}});
}

TriangleMesh stairs_mesh()
{
    return extrude_profile({{0, 0}, {45, 0}, {45, 18}, {30, 18}, {30, 12}, {15, 12}, {15, 6}, {0, 6}},
                           {{0, 1, 6}, {0, 6, 7}, {1, 4, 6}, {4, 5, 6}, {1, 2, 4}, {2, 3, 4}});
}

TriangleMesh cut_mesh(bool rounded, bool blind = false, bool lip = false)
{
    indexed_triangle_set mesh;
    auto ring = [&](float radius, float z) {
        for (float sign : {1.f, -1.f}) {
            if (rounded) {
                for (int i = 0; i <= 16; ++i) {
                    const double a = PI * (i / 16. - 0.5);
                    mesh.vertices.emplace_back(sign * (6.f + radius * float(std::cos(a))), sign * radius * float(std::sin(a)), z);
                }
            } else {
                mesh.vertices.emplace_back(sign * (6.f + radius), -sign * radius, z);
                mesh.vertices.emplace_back(sign * (6.f + radius), sign * radius, z);
            }
        }
    };
    ring(9.f, 0.f);
    ring(9.f, 6.f);
    ring(4.f, 6.f);
    if (lip) {
        ring(4.f, 4.1f);
        ring(3.f, 4.f);
        ring(4.f, 3.9f);
    }
    ring(4.f, blind ? 2.f : 0.f);
    return ring_walls(std::move(mesh), rounded ? 34 : 4, blind);
}

TriangleMesh hollow_shaft(const std::vector<Vec2f>& profile)
{
    indexed_triangle_set mesh;
    for (const auto& p : profile)
        for (int i = 0; i < 64; ++i) {
            const double a = 2. * PI * i / 64;
            mesh.vertices.emplace_back(float(p.x() * std::cos(a)), float(p.x() * std::sin(a)), p.y());
        }
    return ring_walls(std::move(mesh), 64);
}

// One connected base, with a bore along X in each ear. The optional
// distortion keeps all four cardinal radii correct on the second ear.
TriangleMesh clevis_mesh(bool both = true, double distortion = 0.)
{
    indexed_triangle_set mesh;
    constexpr int sides = 64, stride = sides + 6;
    const float stations[] = {0, 9, 33, 42};
    for (int j = 0; j < 4; ++j) {
        const int row = int(mesh.vertices.size());
        const float x = stations[j];
        for (const Vec2f& p : {Vec2f(0, 0), Vec2f(16, 0), Vec2f(16, 10), Vec2f(0, 10), Vec2f(0, 36), Vec2f(16, 36)})
            mesh.vertices.emplace_back(x, p.x(), p.y());
        for (int i = 0; i < sides; ++i) {
            const double a = PI + 2. * PI * i / sides;
            const double r = 4. + (j < 2 ? 0. : distortion * std::pow(std::sin(2. * a), 2));
            mesh.vertices.emplace_back(x, float(8. + r * std::cos(a)), float(27. + r * std::sin(a)));
        }
        auto cap = [&](int a, int b, int c) {
            mesh.indices.emplace_back(row + a, row + (j % 2 ? b : c), row + (j % 2 ? c : b));
        };
        auto wall = [&](int a, int b) {
            mesh.indices.emplace_back(row + a, row + b, row + b + stride);
            mesh.indices.emplace_back(row + a, row + b + stride, row + a + stride);
        };
        if (j == 0 || j == 3) {
            cap(0, 1, 2);
            cap(0, 2, 3);
        }
        if (j < 3) {
            wall(0, 1);
            wall(1, 2);
            wall(3, 0);
            if (j == 1 || (j == 2 && !both))
                wall(2, 3);
        }
        if (!both && j >= 2)
            continue;
        const int corners[] = {3, 2, 5, 4};
        for (int i = 0; i < sides; ++i) {
            const int corner = i / (sides / 4), next = 6 + (i + 1) % sides;
            cap(corners[corner], next, 6 + i);
            if ((i + 1) % (sides / 4) == 0)
                cap(corners[corner], corners[(corner + 1) % 4], next);
            if (j % 2 == 0)
                wall(next, 6 + i);
        }
        if (j % 2 == 0) {
            wall(2, 5);
            wall(5, 4);
            wall(4, 3);
        }
    }
    return TriangleMesh(std::move(mesh));
}
} // namespace

TEST_CASE("A pin centered between ears requires two coaxial closed bores and a clear path", "[AIPrintAssistant][fast]")
{
    AI::DesignPartSpec spec;
    spec.holes.push_back({Vec3d(21., 8., 27.), 'x', 8., 7.5});
    SECTION("Two closed rings preserve the requested center and expose both measured stations")
    {
        auto mesh = clevis_mesh();
        const auto result = AI::check_design_part(mesh, spec);
        INFO(result.report.dump());
        REQUIRE(result.passed);
        const auto& hole = result.report.at("holes").at(0);
        CHECK(hole.at("center_mm") == json::array({21., 8., 27.}));
        CHECK(hole.at("expected_mm") == 8.);
        const auto& stations = hole.at("paired_sections_axis_min_max_mm");
        REQUIRE(stations.size() == 2);
        CHECK_THAT(stations.at(0).at(0).get<double>(), WithinAbs(4.5, 1e-5));
        CHECK_THAT(stations.at(1).at(0).get<double>(), WithinAbs(37.5, 1e-5));
        CHECK_THAT(hole.at("measured_mm").get<double>(), WithinAbs(8. * std::cos(PI / 64), 1e-4));
        mesh.rotate_z(float(PI / 2));
        mesh.translate(8.f, -21.f, -27.f);
        spec.holes[0].center_mm = Vec3d::Zero();
        spec.holes[0].axis = 'y';
        CHECK(AI::check_design_part(mesh, spec).passed);
    }
    SECTION("An explicit shared pin still needs both ears when its station is within a closed bore")
    {
        spec.holes.front().center_mm.x() = 4.5;
        spec.holes.front().paired = true;
        CHECK(AI::check_design_part(clevis_mesh(), spec).passed);
        const auto missing = AI::check_design_part(clevis_mesh(false), spec);
        REQUIRE_FALSE(missing.passed);
        CHECK(missing.report.at("issues").at(0).at("code") == "paired_bore_missing");
        auto feature = AI::parse_design_part_spec(json::parse(R"({"part":"","features":[{"kind":"bore","axis":"x",
                  "diameter_mm":8,"center_mm":[4.5,8,27],"paired":true}]})"));
        CHECK(AI::check_design_part(clevis_mesh(), feature).passed);
        CHECK_FALSE(AI::check_design_part(clevis_mesh(false), feature).passed);
    }
    SECTION("One closed ear on only one side is insufficient")
    {
        const auto result = AI::check_design_part(clevis_mesh(false), spec);
        CHECK(result.report.at("issues").at(0).at("code") == "hole_not_enclosed");
    }
    SECTION("One distorted ring cannot hide behind a correct minimum clearance")
    {
        const auto result = AI::check_design_part(clevis_mesh(true, 0.5), spec);
        CHECK(result.report.at("issues").at(0).at("code") == "hole_diameter");
    }
    SECTION("A pair of open slots cannot qualify as a common bore")
    {
        auto slot = cradle_mesh(8.f), second = slot;
        second.translate(36.f, 0.f, 0.f);
        its_merge(slot.its, second.its);
        spec.solids = 2;
        spec.holes[0].center_mm = Vec3d(21., 9., 12.);
        const auto result = AI::check_design_part(slot, spec);
        CHECK(result.report.at("issues").at(0).at("code") == "hole_not_enclosed");
    }
    SECTION("A thin obstruction anywhere on the axis still blocks the pin")
    {
        auto mesh = clevis_mesh(), block = make_cube(0.01, 2., 2.);
        block.translate(14.f, 7.f, 26.f);
        its_merge(mesh.its, block.its);
        spec.solids = 2;
        CHECK(AI::check_design_part(mesh, spec).report.at("issues").at(0).at("code") == "hole_blocked");
    }
    SECTION("Nominal fastener clearance remains mandatory")
    {
        spec.holes[0].nominal_mm = 8.;
        CHECK(AI::check_design_part(clevis_mesh(), spec).report.at("issues").at(0).at("code") == "no_screw_clearance");
    }
}

TEST_CASE("Body checks require dominant flat exterior faces", "[AIPrintAssistant][fast][AICreative]")
{
    CHECK_THROWS(AI::parse_design_part_spec({{"part",""}, {"body_size_mm", {32,32}}}));
    CHECK_THROWS(AI::parse_design_part_spec({{"part",""}, {"body_size_mm", {-1,32,0}}}));
    const auto target = AI::parse_design_part_spec({{"part",""}, {"body_size_mm", {32,0,0}}});
    const auto box = make_cube(32., 25., 20.);
    const auto measured = AI::check_design_part(box, target);
    CHECK(measured.passed);
    CHECK(measured.report.at("body_size_mm") == json::array({32,nullptr,nullptr}));
    auto sloped = box;
    for (auto& vertex : sloped.its.vertices)
        vertex.x() += 0.3f * vertex.z();
    const auto uncertain = AI::check_design_part(sloped, target);
    REQUIRE_FALSE(uncertain.passed);
    CHECK(uncertain.report.at("issues")[0].at("code") == "body_unmeasurable");
}

TEST_CASE("Feature declarations are bounded and specific to the measurement", "[AIPrintAssistant][fast]")
{
    CHECK(AI::design_part_schema()["properties"]["features"]["maxItems"] == 8);
    const json cylinder = {{"kind", "cylinder"}, {"axis", "z"}, {"diameter_mm", 10}};
    CHECK_THROWS(AI::parse_design_part_spec({{"part", ""}, {"features", std::vector<json>(9, cylinder)}}));
    CHECK_THROWS(with_feature({{"kind", "gap"}, {"axis", "z"}, {"width_mm", 13}}));
    CHECK_THROWS(with_feature({{"kind", "pocket"}, {"axis", "z"}, {"diameter_mm", 4.6}}));
    CHECK_THROWS(with_feature({{"kind", "cylinder"}, {"axis", "x"}, {"diameter_mm", 0}}));
    CHECK_THROWS(with_feature({{"kind", "gap"}, {"axis", "y"}, {"width_mm", 13}, {"depth_mm", 1}}));
    CHECK_THROWS(with_feature({{"kind", "gap"}, {"axis", "y"}, {"width_mm", 13}, {"center_mm", {1, 2}}}));
    CHECK_THROWS(with_feature({{"kind", "steps"}, {"axis", "z"}, {"lengths_mm", {2, 5}}, {"heights_mm", {2, 7}}}));
    CHECK_THROWS(with_feature({{"kind", "steps"}, {"axis", "x"}, {"lengths_mm", {2, 5}}, {"heights_mm", {2, 2}}}));
    CHECK_THROWS(with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {2000, 1}}, {"diameters_mm", {9, 8}}}));
    CHECK_THROWS(with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {3, 4}}, {"diameters_mm", {9, 8, 7}}}));
    CHECK_THROWS(with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {3, 0}}, {"diameters_mm", {9, 8}}}));
    CHECK_THROWS(with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", std::vector<double>(13, 1.)},
                               {"diameters_mm", std::vector<double>(13, 2.)}}));
    CHECK_THROWS(with_feature({{"kind", "slot"}, {"axis", "z"}, {"along", "z"}, {"length_mm", 20}, {"width_mm", 8}}));
    CHECK_THROWS(with_feature({{"kind", "slot"}, {"axis", "z"}, {"along", "y"}, {"length_mm", 8}, {"width_mm", 8}}));
    CHECK_THROWS(with_feature({{"kind", "window"}, {"axis", "z"}, {"along", "x"}, {"length_mm", 20}, {"width_mm", 8}, {"side", "min"}}));
}

TEST_CASE("Windows and rounded slots measure the inside shape, floor and clearance between sections", "[AIPrintAssistant][fast]")
{
    for (bool rounded : {false, true}) {
        const char* kind = rounded ? "slot" : "window";
        CAPTURE(kind);
        auto spec = with_feature({{"kind", kind}, {"axis", "z"}, {"along", "x"}, {"length_mm", 20}, {"width_mm", 8}});
        auto through = cut_mesh(rounded);
        auto blind = cut_mesh(rounded, true);
        const auto fit = AI::check_design_part(through, spec);
        INFO(fit.report.dump());
        REQUIRE(fit.passed);
        CHECK_FALSE(AI::check_design_part(blind, spec).passed);
        CHECK_FALSE(AI::check_design_part(cut_mesh(!rounded), spec).passed);
        const auto lip = AI::check_design_part(cut_mesh(rounded, false, true), spec);
        REQUIRE_FALSE(lip.passed);
        CHECK(lip.report.at("features").at(0).at("status") == "cut_obstructed");
        spec.features[0].depth_mm = 4.;
        CHECK_FALSE(AI::check_design_part(through, spec).passed);
        CHECK(AI::check_design_part(blind, spec).passed);
        spec.features[0].depth_mm = 3.;
        CHECK_FALSE(AI::check_design_part(blind, spec).passed);
        blind.rotate_x(float(PI / 2));
        blind.translate(10.f, 7.f, 18.f);
        spec = with_feature({{"kind", kind}, {"axis", "y"}, {"along", "x"}, {"length_mm", 20}, {"width_mm", 8},
                             {"side", "min"}, {"depth_mm", 4}, {"center_mm", {10, 1, 18}}});
        CHECK(AI::check_design_part(blind, spec).passed);
        spec.features[0].center_mm = Vec3d(11., 1., 18.);
        CHECK_FALSE(AI::check_design_part(blind, spec).passed);
    }
}

TEST_CASE("Explicit cuts through inclined faces keep their declared axis and full-depth clearance", "[AIPrintAssistant][fast]")
{
    // At x = -10 the upper face is below the lower face at x = 10.
    // No constant Z section can show the complete opening.
    const auto incline = [](TriangleMesh mesh) {
        for (auto& v : mesh.its.vertices)
            v.z() += 0.45f * v.x() - 0.2f * v.y();
        return mesh;
    };
    for (bool rounded : {false, true}) {
        const char* kind = rounded ? "slot" : "window";
        CAPTURE(kind);
        auto spec = with_feature({{"kind", kind}, {"axis", "z"}, {"along", "x"}, {"length_mm", 20}, {"width_mm", 8}});
        const auto through = incline(cut_mesh(rounded));
        const auto fit = AI::check_design_part(through, spec);
        INFO(fit.report.dump());
        CHECK(fit.passed);
        CHECK_FALSE(AI::check_design_part(incline(cut_mesh(!rounded)), spec).passed);
        CHECK_FALSE(AI::check_design_part(incline(cut_mesh(rounded, true)), spec).passed);
        const auto lip = AI::check_design_part(incline(cut_mesh(rounded, false, true)), spec);
        REQUIRE_FALSE(lip.passed);
        CHECK(lip.report.at("features").at(0).at("status") == "cut_obstructed");
        spec.features[0].side = "min";
        CHECK(AI::check_design_part(through, spec).passed);
        spec.features[0].center_mm = Vec3d(0., 0.5, 3.);
        CHECK_FALSE(AI::check_design_part(through, spec).passed);
        spec.features[0].center_mm = Vec3d(60., 0., 3.);
        CHECK_FALSE(AI::check_design_part(through, spec).passed);

        // A cyclic axis permutation preserves winding. Check a translated
        // part whose slot is cut along X and runs lengthwise along Y.
        auto rotated = through;
        for (auto& v : rotated.its.vertices)
            v = Vec3f(v.z() + 17.f, v.x() + 12.f, v.y() - 8.f);
        spec.features[0].axis = 'x';
        spec.features[0].along = 'y';
        spec.features[0].center_mm = Vec3d(20., 12., -8.);
        CHECK(AI::check_design_part(rotated, spec).passed);
        spec.features[0].along = 'z';
        CHECK_FALSE(AI::check_design_part(rotated, spec).passed);
    }
}

TEST_CASE("Steps have full-width rectangular treads and transitions at the requested lengths", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "steps"}, {"axis", "y"}, {"lengths_mm", {15, 15, 15}}, {"heights_mm", {6, 12, 18}}});
    auto stairs = stairs_mesh();
    const auto fit = AI::check_design_part(stairs, spec);
    INFO(fit.report.dump());
    REQUIRE(fit.passed);
    auto displaced = stairs;
    for (auto& vertex : displaced.its.vertices)
        if (vertex.y() == 15.f)
            vertex.y() = 17.f;
    const auto wrong = AI::check_design_part(displaced, spec);
    REQUIRE_FALSE(wrong.passed);
    CHECK(wrong.report.at("features").at(0).at("status") == "steps_profile");
    CHECK(wrong.report.at("features").at(0).at("bands").at(0).at("length_mm") == 17.);
    auto narrow = stairs;
    for (auto& vertex : narrow.its.vertices)
        if (vertex.z() == 18.f && vertex.x() > 0.f)
            vertex.x() = 4.f;
    CHECK_FALSE(AI::check_design_part(narrow, spec).passed);
    stairs.rotate_z(float(-PI / 2));
    stairs.translate(-10.f, 20.f, 5.f);
    spec.features[0].axis = 'x';
    CHECK(AI::check_design_part(stairs, spec).passed);
    spec.features[0].heights_mm[1] = 11.;
    CHECK_FALSE(AI::check_design_part(stairs, spec).passed);
}

TEST_CASE("Shaft bands measure flange lengths and outside diameters independently of the bore", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {4, 14}}, {"diameters_mm", {26, 14}}});
    auto bushing = hollow_shaft({{13, 0}, {13, 4}, {7, 4}, {7, 18}, {3, 18}, {3, 0}});
    spec.holes.push_back({Vec3d(0., 0., 9.), 'z', 6., 0.});
    const auto fit = AI::check_design_part(bushing, spec);
    INFO(fit.report.dump());
    REQUIRE(fit.passed);
    spec.holes.clear();
    bushing.rotate_y(float(PI / 2));
    bushing.translate(-9.f, -5.f, 4.f);
    spec.features[0].axis = 'x';
    CHECK(AI::check_design_part(bushing, spec).passed);
    spec.features[0].axis = 'z';
    const auto shifted = hollow_shaft({{13, 0}, {13, 5}, {7, 5}, {7, 18}, {3, 18}, {3, 0}});
    const auto wrong = AI::check_design_part(shifted, spec);
    REQUIRE_FALSE(wrong.passed);
    CHECK(wrong.report.at("features").at(0).at("status") == "shaft_profile");
    CHECK(wrong.report.at("features").at(0).at("bands").at(0).at("length_mm") == 5.);
    auto roller = hollow_shaft({{5, 0}, {5, 4}, {10, 4}, {10, 16}, {5, 16}, {5, 20}, {2, 20}, {2, 0}});
    spec = with_feature({{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {4, 12, 4}}, {"diameters_mm", {10, 20, 10}}});
    CHECK(AI::check_design_part(roller, spec).passed);
    const auto neck = hollow_shaft({{5, 0}, {5, 4}, {10, 4}, {10, 6}, {9, 6.1f}, {10, 6.2f}, {10, 16}, {5, 16},
                                    {5, 20}, {2, 20}, {2, 0}});
    CHECK_FALSE(AI::check_design_part(neck, spec).passed);
}

TEST_CASE("Outside diameter is measured along a cylinder even if its envelope is correct", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "cylinder"}, {"axis", "z"}, {"diameter_mm", 10}});
    auto spacer = make_cylinder(5., 12., PI / 32);
    CHECK(AI::check_design_part(spacer, spec).passed);
    auto taper = spacer;
    for (auto& vertex : taper.its.vertices)
        if (vertex.z() == 0.f) {
            vertex.x() *= 0.92f;
            vertex.y() *= 0.92f;
        }
    const auto check = AI::check_design_part(taper, spec);
    INFO(check.report.dump());
    CHECK_FALSE(check.passed);
    CHECK(check.report["issues"][0]["code"] == "cylinder_diameter");
    CHECK_THAT(check.report["size_mm"][0].get<double>(), WithinAbs(10., 0.001));
    CHECK_THAT(check.report["features"][0]["sections_axis_min_max_mm"][2][2].get<double>(), WithinAbs(9.6, 0.001));
    spec.features[0].axis = 'x';
    spacer.rotate_y(float(PI / 2));
    spacer.translate(-6.f, 8.f, 2.f);
    CHECK(AI::check_design_part(spacer, spec).passed);
}

TEST_CASE("Blind pocket clearance includes the facets and depth to the floor", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "pocket"}, {"axis", "z"}, {"diameter_mm", 4.6}, {"depth_mm", 7}});
    auto good = pocket_mesh(64);
    const auto fit = AI::check_design_part(good, spec);
    INFO(fit.report.dump());
    REQUIRE(fit.passed);
    CHECK_THAT(fit.report["features"][0]["measured_depth_mm"].get<double>(), WithinAbs(7., 1e-5));
    const auto coarse = AI::check_design_part(pocket_mesh(8), spec);
    CHECK_FALSE(coarse.passed);
    CHECK(coarse.report["issues"][0]["code"] == "pocket_diameter");
    CHECK_THAT(coarse.report["features"][0]["measured_mm"].get<double>(), WithinAbs(4.6 * std::cos(PI / 8), 0.001));
    CHECK_FALSE(AI::check_design_part(pocket_mesh(64, true), spec).passed);
    CHECK_FALSE(AI::check_design_part(make_torus(5., 2.), spec).passed);
    spec.features[0].depth_mm = 6.;
    CHECK(AI::check_design_part(good, spec).report["issues"][0]["code"] == "pocket_depth");
    spec.features[0].depth_mm = 7.;
    spec.features[0].axis = 'y';
    spec.features[0].side = "min";
    good.rotate_x(float(PI / 2));
    good.translate(5.f, 20.f, 10.f);
    CHECK(AI::check_design_part(good, spec).passed);
}

TEST_CASE("Blind depth starts at the mouth, including a shallow pocket with a long lead-in", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "pocket"}, {"axis", "z"}, {"diameter_mm", 4.6}, {"depth_mm", 7}});
    auto part = pocket_mesh(64);
    SECTION("A raised detail must not add two millimetres of air to a five millimetre pocket")
    {
        for (auto& vertex : part.its.vertices) {
            if (vertex.z() == 5.f)
                vertex.z() = 7.f;
            if (vertex.z() == 12.f && vertex.x() == 10.f)
                vertex.z() = 14.f;
        }
        const auto check = AI::check_design_part(part, spec);
        INFO(check.report.dump());
        REQUIRE_FALSE(check.passed);
        const auto& feature = check.report.at("features").at(0);
        CHECK(feature.at("status") == "pocket_entry_unmeasurable");
        CHECK_THAT(feature.at("face_to_floor_mm").get<double>(), WithinAbs(7., 1e-5));
        CHECK_FALSE(feature.contains("measured_depth_mm"));
    }
    SECTION("A 0.4 mm lead-in reaches past the midpoint of a 0.6 mm cut")
    {
        for (auto& vertex : part.its.vertices)
            if (vertex.z() == 5.f)
                vertex.z() = 11.4f;
        spec.features[0].depth_mm = 0.6;
        const auto check = AI::check_design_part(part, spec);
        INFO(check.report.dump());
        REQUIRE(check.passed);
        const auto& feature = check.report.at("features").at(0);
        CHECK_THAT(feature.at("estimated_lead_in_mm").get<double>(), WithinAbs(0.4, 1e-4));
        CHECK_THAT(feature.at("measured_mm").get<double>(), WithinAbs(4.6, 0.01));
        spec.features[0].diameter_mm = 4.4;
        CHECK(AI::check_design_part(part, spec).report.at("issues").at(0).at("code") == "pocket_diameter");
    }
}

TEST_CASE("A clear gap requires two walls and an unambiguous supported seat", "[AIPrintAssistant][fast]")
{
    auto spec = with_feature({{"kind", "gap"}, {"axis", "y"}, {"width_mm", 13}});
    auto good = cradle_mesh(13.f);
    const auto fit = AI::check_design_part(good, spec);
    INFO(fit.report.dump());
    REQUIRE(fit.passed);
    auto other = cradle_mesh(25.f);
    const auto wrong = AI::check_design_part(other, spec);
    CHECK_FALSE(wrong.passed);
    CHECK(wrong.report["issues"][0]["code"] == "gap_width");
    CHECK_THAT(wrong.report["features"][0]["measured_mm"].get<double>(), WithinAbs(25., 0.005));
    other.translate(20.f, 0.f, 0.f);
    auto ambiguous = good;
    its_merge(ambiguous.its, other.its);
    spec.solids = 2;
    CHECK(AI::check_design_part(ambiguous, spec).report["issues"][0]["code"] == "gap_unmeasurable");
    spec.features[0].center_mm = Vec3d(3., 10., 7.01);
    CHECK(AI::check_design_part(ambiguous, spec).passed);
    spec.features[0].center_mm = Vec3d(3., 2., 7.01);
    CHECK_FALSE(AI::check_design_part(ambiguous, spec).passed);
    spec.features[0].center_mm.reset();
    spec.solids = 1;
    spec.features[0].up = 'x';
    good.rotate_y(float(PI / 2));
    CHECK(AI::check_design_part(good, spec).passed);
}

namespace {
json two_part_assembly()
{
    return {{"placements", json::array({{{"part", "box"}},
                                        {{"part", "lid"}, {"rotate_deg", {180, 0, 0}}, {"translate_mm", {1, 3, 6.3}}}})},
            {"pairs", json::array({{{"a", "lid"}, {"b", "box"}, {"min_clearance_mm", 0.2}}})}};
}
} // namespace

TEST_CASE("Assembly declarations require named placements and valid insertion paths", "[AIPrintAssistant][fast]")
{
    CHECK(AI::design_assembly_schema()["properties"]["placements"]["maxItems"] == 8);
    auto value = two_part_assembly();
    SECTION("same name twice") { value["placements"][1]["part"] = "box"; }
    SECTION("unknown pair member") { value["pairs"][0]["a"] = "clip"; }
    SECTION("duplicate pair") { value["pairs"].push_back({{"a", "box"}, {"b", "lid"}}); }
    SECTION("invalid rotation") { value["placements"][0]["rotate_deg"] = {180, 0}; }
    SECTION("negative clearance") { value["pairs"][0]["min_clearance_mm"] = -0.1; }
    SECTION("engagement without insertion") { value["pairs"][0]["allow_engagement"] = true; }
    SECTION("too many samples")
    {
        value["pairs"][0]["insert_from_mm"] = {0, 0, 2};
        value["pairs"][0]["samples"] = 17;
    }
    CHECK_THROWS(AI::parse_design_assembly_spec(value));
}

TEST_CASE("A turned lid is checked in assembled coordinates, including seating clearance", "[AIPrintAssistant][fast]")
{
    const auto box = make_cube(4, 4, 4), lid = make_cube(2, 2, 2);
    const std::map<std::string, const TriangleMesh*> parts{{"box", &box}, {"lid", &lid}};
    auto spec = AI::parse_design_assembly_spec(two_part_assembly());
    const auto pose = AI::design_assembly_poses(spec).at("lid");
    const Vec3d corner = pose * Vec3d(0., 2., 2.);
    CHECK((corner - Vec3d(1., 1., 4.3)).norm() < 1e-8);
    const auto fit = AI::check_design_assembly(parts, spec);
    INFO(fit.report.dump());
    REQUIRE(fit.passed);
    CHECK_THAT(fit.report["pairs"][0]["measured_mm"].get<double>(), WithinAbs(0.3, 1e-6));
    spec.pairs[0].min_clearance_mm = 0.4;
    CHECK(AI::check_design_assembly(parts, spec).report["issues"][0]["code"] == "assembly_clearance");
    spec.pairs.clear(); // Unlisted pairs are still checked.
    spec.placements[1].translate_mm.z() = 6.;
    CHECK(AI::check_design_assembly(parts, spec).passed); // Face contact.
    for (double z : {5.5, 3.}) {
        spec.placements[1].translate_mm.z() = z;
        const auto clash = AI::check_design_assembly(parts, spec);
        CHECK_FALSE(clash.passed);
        CHECK(clash.report["issues"][0]["code"] == "seated_collision");
    }
    const auto missing = AI::check_design_assembly({{"box", &box}, {"other", &lid}}, spec);
    CHECK_FALSE(missing.passed);
    CHECK(missing.report["checked"] == false);
}

TEST_CASE("Crossing beams collide even when all corners lie outside the other beam", "[AIPrintAssistant][fast]")
{
    const auto a = make_cube(8, 2, 1.5), b = make_cube(2, 8, 2);
    AI::DesignAssemblySpec spec;
    spec.placements = {{"beam", Vec3d(-4., -1., -0.75)}, {"rail", Vec3d(-1., -4., -1.)}};
    const auto check = AI::check_design_assembly({{"beam", &a}, {"rail", &b}}, spec);
    CHECK_FALSE(check.passed);
    CHECK(check.report["issues"][0]["code"] == "seated_collision");
    spec.placements[1].translate_mm.z() = 1.;
    const auto separated = AI::check_design_assembly({{"beam", &a}, {"rail", &b}}, spec);
    REQUIRE(separated.passed);
    CHECK_THAT(separated.report["pairs"][0]["measured_mm"].get<double>(), WithinAbs(0.25, 1e-6));
}

TEST_CASE("Insertion engagement is limited to the declared moving pair between the endpoints", "[AIPrintAssistant][fast]")
{
    const auto body = make_cube(4, 4, 4), clip = make_cube(2, 2, 2);
    std::map<std::string, const TriangleMesh*> parts{{"body", &body}, {"clip", &clip}};
    auto spec = AI::parse_design_assembly_spec({
        {"placements", json::array({{{"part", "clip"}, {"translate_mm", {0, 0.5, 0.5}}},
                                    {{"part", "body"}, {"translate_mm", {5, 0, 0}}}})},
        {"pairs", json::array({{{"a", "clip"}, {"b", "body"}, {"insert_from_mm", {12, 0, 0}}, {"samples", 6}}})}});
    const auto blocked = AI::check_design_assembly(parts, spec);
    CHECK_FALSE(blocked.passed);
    CHECK(blocked.report["issues"][0]["code"] == "insertion_blocked");
    spec.pairs[0].allow_engagement = true;
    const auto allowed = AI::check_design_assembly(parts, spec);
    INFO(allowed.report.dump());
    REQUIRE(allowed.passed);
    CHECK(allowed.report["paths"][0]["engagement_samples"] == 3);
    SECTION("Start pose")
    {
        spec.pairs[0].insert_from_mm = Vec3d(6., 0., 0.);
        CHECK(AI::check_design_assembly(parts, spec).report["issues"][0]["code"] == "insertion_blocked");
    }
    SECTION("Seated pose")
    {
        spec.placements[0].translate_mm.x() = 6.;
        CHECK(AI::check_design_assembly(parts, spec).report["issues"][0]["code"] == "seated_collision");
    }
    SECTION("A different part")
    {
        parts.emplace("extra", &clip);
        spec.placements.push_back({"extra", Vec3d(10., 0., 0.)});
        const auto other = AI::check_design_assembly(parts, spec);
        CHECK_FALSE(other.passed);
        CHECK(other.report["issues"][0]["obstacle"] == "extra");
    }
}

TEST_CASE("Out-of-budget assemblies are explicitly unchecked", "[AIPrintAssistant][fast]")
{
    const auto detailed = make_torus(6, 2, PI / 80), lid = make_cube(2, 2, 2);
    const auto check = AI::check_design_assembly({{"box", &detailed}, {"lid", &lid}}, AI::parse_design_assembly_spec(two_part_assembly()));
    CHECK_FALSE(check.passed);
    CHECK(check.report["checked"] == false);
    CHECK(check.report["issues"][0]["code"] == "assembly_too_large");
}
