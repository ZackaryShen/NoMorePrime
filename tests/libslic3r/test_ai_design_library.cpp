#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/AIDesignChecks.hpp"
#include "libslic3r/AIDesignLibrary.hpp"
#include "libslic3r/AIGeneratedModel.hpp"
#include "slic3r/Utils/AIOpenSCAD.hpp"

#include <array>
#include <map>
#include <set>

namespace AI = Slic3r::AIPrintAssistant;
using json   = nlohmann::json;
using Catch::Matchers::WithinAbs;

TEST_CASE("Assistant components expose bounded runnable examples without changing stored code", "[AIPrintAssistant][fast]")
{
    CHECK(AI::design_component_guide().size() < 350);
    CHECK(AI::design_component_schema()["additionalProperties"] == false);
    const auto all = AI::list_design_components(json::object());
    REQUIRE(all["components"].size() == 19);
    CHECK(all.dump().size() < 2200);
    std::set<std::string> names;
    for (const auto& item : all["components"]) {
        const auto name = item.at("name").get<std::string>();
        INFO(name);
        CHECK_FALSE(item.contains("example"));
        const auto details = AI::list_design_components({{"query", name}}).at("components");
        REQUIRE(details.size() == 1);
        CHECK(details[0]["name"] == name);
        CHECK(details[0]["signature"] == item["signature"]);
        CHECK_FALSE(details[0]["description"].get<std::string>().empty());
        const auto example = details[0]["example"].get<std::string>();
        CHECK(names.insert(name).second);
        CHECK(name.rfind("orca_", 0) == 0);
        CHECK(item.at("signature").get<std::string>().rfind(name + "(", 0) == 0);
        CHECK(example.find(name + "(") != std::string::npos);
        const auto request = AI::parse_generate_model({{"name", name}, {"code", example}, {"object_id", ""}});
        CHECK(request.code == example);
        const auto worker = AI::with_design_components(request.code);
        CHECK(worker.rfind(example + "\n", 0) == 0);
        CHECK(worker.find("module " + item["signature"].get<std::string>()) != std::string::npos);
        CHECK_NOTHROW(AI::check_openscad_code(worker));
    }
    const std::string simple = "cube(4);";
    CHECK(AI::with_design_components(simple) == simple);
    CHECK(AI::list_design_components({{"query", "SNAP"}})["components"].size() == 2);
    CHECK(AI::list_design_components({{"query", "unknown"}})["components"].empty());
    CHECK_THROWS(AI::list_design_components({{"query", 42}}));
    CHECK_THROWS(AI::list_design_components({{"query", std::string(161, 'x')}}));
    CHECK_THROWS(AI::list_design_components({{"extra", true}}));
    CHECK_THROWS(AI::check_openscad_code("orca_gusset(); include <extra.scad>"));
}

TEST_CASE("Assistant component discovery distinguishes design prompts from slicer tasks", "[AIPrintAssistant][fast][AIDesignLibrary]")
{
    for (const auto& [prompt, expected] : std::map<std::string, std::string>{
             {"Make a three-step block", "orca_step_block"},
             {"Build printable stairs", "orca_step_block"},
             {"制作一个阶梯块", "orca_step_block"},
             {"Design a stepped shaft", "orca_stepped_shaft"},
             {"Create a flanged bushing with a through bore", "orca_stepped_shaft"},
             {"设计一个法兰衬套", "orca_stepped_shaft"},
             {"Make an obround slot", "orca_obround_slot"},
             {"制作一个带长圆孔的安装板", "orca_obround_slot"},
             {"Make a counterbored screw hole", "orca_counterbore"},
             {"设计一个有平底沉孔的零件", "orca_counterbore"},
             {"Build an open clip for an 8 mm cable", "orca_cable_clip"},
             {"设计一个电线夹", "orca_cable_clip"},
             {"Design a side-printed hook with teardrop holes", "orca_wall_hook"},
             {"制作一个挂钩", "orca_wall_hook"},
             {"Create a desktop phone stand with a cable opening", "orca_phone_stand"},
             {"制作一个手机支架", "orca_phone_stand"},
             {"Dessine un crochet mural", "orca_wall_hook"}}) {
        INFO(prompt);
        const auto hints = AI::design_component_hints(prompt);
        REQUIRE(hints.is_array());
        REQUIRE_FALSE(hints.empty());
        CHECK(hints.size() <= 2);
        CHECK(hints.dump().size() < 1000);
        const auto exact = AI::list_design_components({{"query", expected}}).at("components");
        REQUIRE(exact.size() == 1);
        CHECK(hints[0] == exact[0]);
        CHECK(AI::list_design_components({{"query", prompt}})["components"][0] == hints[0]);
    }

    for (const auto* prompt : {"Design a snap box and lid with screw bosses", "做一个卡扣盒"}) {
        const auto hints = AI::design_component_hints(prompt);
        REQUIRE(hints.size() == 2);
        CHECK(hints[0]["name"] == "orca_snap_box");
        CHECK(hints[1]["name"] == "orca_snap_lid");
    }
    for (const auto* query : {"plate", "hole", "washer", "Make a plate with one round hole", "Design a washer with an M5 bore",
                              "Explain how to print this wall hook", "Make the cable clip print faster", "Slice the stepped shaft",
                              "Why did my phone stand fail?", "制作一个普通垫片", "给手机支架切片", "如何调整线夹的打印速度？"}) {
        INFO(query);
        CHECK(AI::design_component_hints(query).empty());
    }
    CHECK(AI::list_design_components({{"query", "未知零件"}})["components"].empty());
}

#ifdef OPENSCAD_TEST_EXECUTABLE
namespace {
AI::OpenSCADRun::Result build_design(const std::string& code)
{
    AI::check_openscad_code(code);
    AI::OpenSCADRun run(code, OPENSCAD_TEST_EXECUTABLE, {}, false);
    auto            result = run.take();
    INFO(code << "\n" << result.error << "\n" << result.messages);
    REQUIRE(result.ok);
    REQUIRE_FALSE(result.mesh.empty());
    CHECK(result.mesh.stats().manifold());
    CHECK(result.mesh.volume() > 0.);
    CHECK(result.messages.find("WARNING:") == std::string::npos);
    return result;
}
} // namespace
#endif

TEST_CASE("Bundled OpenSCAD builds each advertised component at its documented dimensions", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    const std::map<std::string, std::array<double, 3>> expected = {
        {"orca_rounded_box", {60., 40., 20.}},    {"orca_snap_box", {80., 51.2, 24.}},   {"orca_snap_lid", {85.7, 55.7, 6.4}},
        {"orca_screw_boss", {9., 9., 8.}},        {"orca_teardrop_hole", {20., 6., 14.}}, {"orca_dovetail_joint", {13., 5., 25.}},
        {"orca_threaded_insert", {10., 10., 8.}}, {"orca_honeycomb_panel", {60., 40., 2.}},
        {"orca_cable_clip", {9.6, 10.06, 10.}},   {"orca_gusset", {24., 4., 16.}},        {"orca_step_block", {32., 16., 16.}},
        {"orca_stepped_shaft", {26., 26., 18.}},  {"orca_obround_slot", {30., 14., 4.}},   {"orca_counterbore", {24., 16., 8.}},
        {"orca_linear_ramp", {50., 24., 15.}},    {"orca_bolt_flange", {56., 56., 6.}},    {"orca_slotted_bar", {80., 20., 5.}},
        {"orca_wall_hook", {63., 32., 16.}},      {"orca_phone_stand", {76., 68., 78.}}};
    const auto all = AI::list_design_components(json::object());
    for (const auto& item : all["components"]) {
        const auto name = item.at("name").get<std::string>();
        INFO(name);
        const auto details = AI::list_design_components({{"query", name}}).at("components");
        REQUIRE(details.size() == 1);
        const auto result = build_design(details[0].at("example").get<std::string>());
        const auto bounds = result.mesh.bounding_box();
        CHECK_THAT(bounds.min.z(), WithinAbs(0., 0.001));
        for (size_t i = 0; i < 3; ++i)
            CHECK_THAT(bounds.size()[i], WithinAbs(expected.at(name)[i], 0.02));
    }
#endif
}

TEST_CASE("Bundled OpenSCAD validates component interfaces away from the default sizes", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    SECTION("Step runs accumulate while the tread heights stay absolute")
    {
        const auto result = build_design("orca_step_block([[8,6],[12,17],[7,10]],11);");
        AI::DesignPartSpec spec;
        spec.size_mm = Slic3r::Vec3d(27, 11, 17);
        AI::DesignFeature bands;
        bands.kind       = "steps";
        bands.axis       = 'x';
        bands.up         = 'z';
        bands.lengths_mm = {8, 12, 7};
        bands.heights_mm = {6, 17, 10};
        spec.features.push_back(bands);
        const auto checked = AI::check_design_part(result.mesh, spec);
        INFO(checked.report.dump());
        CHECK(checked.passed);
    }
    SECTION("The shaft has three full cylindrical stages and one coaxial through bore")
    {
        const auto result = build_design("orca_stepped_shaft([[24,3],[12,11],[18,4]],6.5);");
        AI::DesignPartSpec spec;
        spec.size_mm = Slic3r::Vec3d(24, 24, 18);
        spec.holes.push_back({Slic3r::Vec3d(0., 0., 7.), 'z', 6.5, 6.});
        AI::DesignFeature bands;
        bands.kind         = "shaft";
        bands.axis         = 'z';
        bands.lengths_mm   = {3, 11, 4};
        bands.diameters_mm = {24, 12, 18};
        spec.features.push_back(bands);
        const auto checked = AI::check_design_part(result.mesh, spec);
        INFO(checked.report.dump());
        CHECK(checked.passed);
    }
    SECTION("A solid shaft retains its core")
    {
        const auto core = build_design("intersection(){orca_stepped_shaft([[15,5],[8,9]]); cylinder(d=5,h=15,$fn=32);}");
        CHECK_THAT(core.mesh.bounding_box().size().z(), WithinAbs(14., 0.001));
    }
    SECTION("Slot length includes both rounded ends and the cutter is centered")
    {
        auto slot = build_design("orca_obround_slot(23,7,10);");
        const auto bounds = slot.mesh.bounding_box();
        CHECK_THAT(bounds.center().norm(), WithinAbs(0., 0.001));
        CHECK_THAT(bounds.size().x(), WithinAbs(23., 0.001));
        CHECK_THAT(bounds.size().y(), WithinAbs(7., 0.001));
        CHECK_THAT(bounds.size().z(), WithinAbs(10., 0.001));
        CHECK_THAT(slot.mesh.volume(), WithinAbs(10. * (16. * 7. + 3.14159265 * 3.5 * 3.5), 0.5));
    }
    SECTION("The counterbore leaves a shoulder at the requested depth")
    {
        const auto result = build_design(R"scad(
            intersection(){
                difference(){
                    cube([24,16,10]);
                    translate([12,8,10]) orca_counterbore(4,10,9,3.5);
                }
                translate([15,8,0]) cylinder(d=1,h=11,$fn=32);
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().size().z(), WithinAbs(6.5, 0.001));
    }
    SECTION("The hook leaves the mounting passages accessible on both sides of the arm")
    {
        const auto result = build_design("orca_wall_hook([75,36,14],6,8,5.5,55);");
        AI::DesignPartSpec spec;
        spec.size_mm = Slic3r::Vec3d(75, 36, 14);
        for (double x : {10., 65.})
            spec.holes.push_back({Slic3r::Vec3d(x, 3., 7.), 'y', 5.5, 5.});
        const auto checked = AI::check_design_part(result.mesh, spec);
        INFO(checked.report.dump());
        CHECK(checked.passed);
    }
    SECTION("The stand keeps a centered cable path up to the rear bridge")
    {
        const auto result = build_design(R"scad(
            translate([100,0,0]) cube(1);
            intersection(){
                orca_phone_stand(72,64,80,18,14,5,9);
                translate([27.01,-1,-1]) cube([17.98,59.99,82]);
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().min.x(), WithinAbs(100., 0.001));
    }
    SECTION("Bad dimensions do not produce printable solids")
    {
        for (const auto* code : {"orca_step_block([[5,8],[6,0]],4);", "orca_stepped_shaft([[12,5],[7,5]],7);",
                                 "orca_obround_slot(3,5,8);", "orca_obround_slot(6,6,8);", "orca_step_block([[4,2]]);",
                                 "orca_counterbore(4,3,7,3);", "orca_wall_hook(pitch=12);",
                                 "orca_phone_stand(width=30,gap=32);"}) {
            INFO(code);
            AI::OpenSCADRun run(code, OPENSCAD_TEST_EXECUTABLE, {}, false);
            const auto      result = run.take();
            CHECK_FALSE(result.ok);
            CHECK(result.messages.find("Assertion") != std::string::npos);
        }
    }
#endif
}

TEST_CASE("Assistant component interfaces pass nominal geometry checks", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    // A small witness cube keeps the render nonempty. Any material left at the tested interface
    // extends the resulting mesh back toward the origin. No physical fit or spring force is inferred.
    SECTION("Seated lid skirt and detents clear the box below the rim")
    {
        // The rim and ceiling intentionally touch at Z=24. OpenSCAD can retain that coplanar
        // intersection in the STL. Stop 0.001 mm below it, with both parts still in their exact
        // seated poses. The assembly test separately measures the contact at the rim.
        const auto result = build_design(R"scad(
            translate([100,0,0]) cube(1);
            intersection(){
                orca_snap_box();
                translate([0,0,26]) rotate([180,0,0]) orca_snap_lid();
                translate([-50,-40,-1]) cube([100,80,24.999]);
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().min.x(), WithinAbs(100., 0.001));
    }
    SECTION("Detents engage when lifting the lid")
    {
        const auto result = build_design(R"scad(
            intersection(){
                orca_snap_box();
                translate([0,0,27.6]) rotate([180,0,0]) orca_snap_lid();
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().size().y(), WithinAbs(51.2, 0.01));
    }
    SECTION("Teardrop passes a round shaft through the roof transition")
    {
        const auto result = build_design(R"scad(
            translate([100,0,0]) cube(1);
            difference(){
                rotate([90,0,0]) cylinder(d=4.499,h=8,center=true,$fn=128);
                orca_teardrop_hole(4.5,10);
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().min.x(), WithinAbs(100., 0.001));
    }
    SECTION("Blind insert pocket leaves the specified floor")
    {
        const auto result = build_design(R"scad(
            intersection(){
                difference(){
                    cylinder(d=10,h=8,$fn=48);
                    translate([0,0,8]) orca_threaded_insert(4.6,6);
                }
                cylinder(d=4,h=9,$fn=32);
            }
        )scad");
        CHECK_THAT(result.mesh.bounding_box().size().z(), WithinAbs(2., 0.001));
    }
    SECTION("Invalid engagement is rejected")
    {
        AI::OpenSCADRun run("orca_snap_lid(lip=0.4,gap=0.5);", OPENSCAD_TEST_EXECUTABLE, {}, false);
        const auto      result = run.take();
        CHECK_FALSE(result.ok);
        CHECK(result.messages.find("0 < gap < lip") != std::string::npos);
    }
#endif
}

TEST_CASE("Assistant design references rank relevant local examples and validate tool arguments", "[AIPrintAssistant][fast]")
{
    CHECK(AI::design_reference_schema()["additionalProperties"] == false);
    const auto phone = AI::search_design_references({{"query", "box PHONE stand with cable cutout"}, {"limit", 1}});
    REQUIRE(phone["matches"] == 2);
    REQUIRE(phone["results"].size() == 1);
    CHECK(phone["results"][0]["id"] == "phone_stand");
    CHECK_FALSE(phone["results"][0]["preview"].get<std::string>().empty());
    CHECK(phone["note"].get<std::string>().find("reply_language") != std::string::npos);
    for (const auto& [query, expected] : std::map<std::string, std::string>{
             {"screw wall hook", "wall_hook"}, {"挂钩", "wall_hook"}, {"手机支架", "phone_stand"}, {"带卡扣的盒子", "snap_box"}}) {
        const auto result = AI::search_design_references({{"query", query}});
        REQUIRE(result.at("results").size() == 1);
        CHECK(result["results"][0]["id"] == expected);
        CHECK_FALSE(result["results"][0]["matched_terms"].empty());
    }
    const auto all = AI::search_design_references({{"query", "hook box stand"}, {"limit", 3}});
    REQUIRE(all["results"].size() == 3);
    CHECK(all.dump().size() < 5000);
    for (const auto& result : all["results"]) {
        const auto model = AI::parse_generate_model(result.at("generate_model"));
        CHECK(model.object_id.empty());
        CHECK_FALSE(model.design.is_null());
        for (const auto& part : model.parts)
            CHECK_NOTHROW(AI::part_program(model.code, part));
    }
    CHECK(AI::search_design_references({{"query", "hook box stand"}})["results"].size() == 2);
    CHECK(AI::search_design_references({{"query", "lithophane"}})["results"].empty());
    CHECK_THROWS(AI::search_design_references(json::object()));
    CHECK_THROWS(AI::search_design_references({{"query", "  \t"}}));
    CHECK_THROWS(AI::search_design_references({{"query", "box"}, {"limit", 4}}));
    CHECK_THROWS(AI::search_design_references({{"query", "box"}, {"limit", 0}}));
    CHECK_THROWS(AI::search_design_references({{"query", "box"}, {"limit", 1.5}}));
    CHECK_THROWS(AI::search_design_references({{"query", "box"}, {"extra", true}}));
}

TEST_CASE("Bundled OpenSCAD reference parts meet their declared design checks", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    const auto all = AI::search_design_references({{"query", "hook box stand"}, {"limit", 3}});
    REQUIRE(all["results"].size() == 3);
    for (const auto& result : all["results"]) {
        const auto model = AI::parse_generate_model(result.at("generate_model"));
        INFO(model.name);
        std::map<std::string, Slic3r::TriangleMesh> assembled;
        for (const auto& part : model.design.at("parts")) {
            const auto spec   = AI::parse_design_part_spec(part);
            const auto code   = spec.part.empty() ? model.code : AI::part_program(model.code, spec.part);
            const auto built  = build_design(code);
            const auto checks = AI::check_design_part(built.mesh, spec);
            INFO(checks.report.dump());
            CHECK(checks.passed);
            if (model.design.contains("assembly"))
                assembled.emplace(spec.part, built.mesh);
            if (result["id"] == "wall_hook") {
                REQUIRE(spec.holes.size() == 2);
                CHECK(spec.holes[1].center_mm.x() - spec.holes[0].center_mm.x() == 43.);
                CHECK(spec.holes[0].nominal_mm == 4.);
                CHECK(spec.holes[0].diameter_mm == 4.5);
            }
        }
        if (result["id"] == "snap_box") {
            const auto spec = AI::parse_design_assembly_spec(model.design.at("assembly"));
            const auto fit = AI::check_design_assembly({{"box", &assembled.at("box")}, {"lid", &assembled.at("lid")}}, spec);
            INFO(fit.report.dump());
            REQUIRE(fit.passed);
            CHECK(fit.report["pairs"][0]["collision"] == false);
            CHECK_THAT(fit.report["pairs"][0]["measured_mm"].get<double>(), WithinAbs(0., 0.001));
            CHECK(fit.report["paths"][0]["engagement_samples"].get<size_t>() > 0);
            CHECK(fit.report["paths"][0]["blocked_samples"] == 0);
        }
        if (result["id"] == "phone_stand") {
            // The center channel is open all the way from the front to the rear crosspiece.
            const auto witness = build_design("module stand(){\n" + model.code +
                                              "\n}\ntranslate([100,0,0]) cube(1);\n"
                                              "intersection(){stand(); translate([30.01,-1,-1]) cube([15.98,58.99,80]);}");
            CHECK_THAT(witness.mesh.bounding_box().min.x(), WithinAbs(100., 0.001));
        }
    }
#endif
}

TEST_CASE("Assistant components distinguish ramps, bolt circles and slotted bars", "[AIPrintAssistant][fast][AIDesignLibrary]")
{
    for (const auto& [prompt, expected] : std::map<std::string, std::string>{
             {"Build a wedge with two obround slots", "orca_linear_ramp"},
             {"Create a tapered shim", "orca_linear_ramp"},
             {"制作一个带平台的斜坡", "orca_linear_ramp"},
             {"设计一块楔形垫块", "orca_linear_ramp"},
             {"Design a disk with six holes on a bolt circle", "orca_bolt_flange"},
             {"制作一个圆形法兰盘", "orca_bolt_flange"},
             {"Make a slotted mounting bar", "orca_slotted_bar"},
             {"做一个带两个长圆孔的安装条", "orca_slotted_bar"},
             {"Make a stepped wedge", "orca_step_block"},
             {"Design a flanged bushing", "orca_stepped_shaft"}}) {
        INFO(prompt);
        const auto hints = AI::design_component_hints(prompt);
        REQUIRE_FALSE(hints.empty());
        CHECK(hints[0]["name"] == expected);
        CHECK(hints.dump().size() < 1000);
        CHECK(AI::list_design_components({{"query", prompt}})["components"][0] == hints[0]);
    }
    for (const auto* prompt : {"Slice this wedge", "Create a spiral ramp", "Make a tapered shaft", "Make a plain bar",
                               "Design a plate with rectangular slots", "给法兰盘切片"}) {
        INFO(prompt);
        CHECK(AI::design_component_hints(prompt).empty());
    }
}

TEST_CASE("Explicit through slots on a sloped ramp use local material heights", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    // At the slot centers the roof is 6 and 16 mm high. Neither opening
    // can have a closed contour at the ramp's overall height of 20 mm.
    AI::DesignPartSpec spec;
    spec.size_mm = Slic3r::Vec3d(54, 28, 20);
    for (double x : {12., 42.}) {
        AI::DesignFeature slot;
        slot.kind      = "slot";
        slot.axis      = 'z';
        slot.along     = 'y';
        slot.center_mm = Slic3r::Vec3d(x, 14., 1.);
        slot.length_mm = 16.;
        slot.width_mm  = 6.;
        spec.features.push_back(slot);
    }

    const std::string first = "difference(){orca_linear_ramp(54,28,2,20);"
                              "translate([12,14,10]) rotate([0,0,90]) orca_obround_slot(16,6,22);";
    const std::string second = "translate([42,14,10]) rotate([0,0,90]) orca_obround_slot(16,6,22);";
    const auto check = [&](const std::string& cutter, const std::string& obstruction, bool expected) {
        const auto ramp = build_design(first + cutter + "}" + obstruction);
        const auto result = AI::check_design_part(ramp.mesh, spec);
        INFO(result.report.dump());
        REQUIRE(result.report.at("mesh_valid") == true);
        REQUIRE(result.report.at("features").size() == 2);
        CHECK(result.report.at("features").at(0).at("status") == "passed");
        CHECK(result.passed == expected);
        CHECK((result.report.at("features").at(1).at("status") == "passed") == expected);
    };
    SECTION("Both slots cut through the full ramp") { check(second, "", true); }
    SECTION("One opening is missing") { check("", "", false); }
    SECTION("The second slot is too narrow")
    {
        check("translate([42,14,10]) rotate([0,0,90]) orca_obround_slot(16,5,22);", "", false);
    }
    SECTION("The second slot is too wide")
    {
        check("translate([42,14,10]) rotate([0,0,90]) orca_obround_slot(16,8,22);", "", false);
    }
    SECTION("The second slot is misplaced but its intended centerline is still clear")
    {
        check("translate([43,14,10]) rotate([0,0,90]) orca_obround_slot(16,6,22);", "", false);
    }
    SECTION("A thin membrane closes the second opening above the floor")
    {
        check(second, "translate([38,5,5.75]) cube([8,18,0.25]);", false);
    }
    SECTION("A side intrusion leaves the centerline clear but blocks the full profile")
    {
        check(second, "translate([38,10,5.75]) cube([2.25,2,0.25]);", false);
    }
#endif
}

TEST_CASE("Bundled OpenSCAD preserves ramp, flange and slotted bar interfaces", "[AIPrintAssistant][AIDesignLibrary]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    SECTION("A plateau occupies the last six millimetres of the total run")
    {
        auto ramp = build_design("orca_linear_ramp(42,13,2,14,6);");
        CHECK_THAT(ramp.mesh.bounding_box().min.norm(), WithinAbs(0., 0.001));
        CHECK_THAT(ramp.mesh.volume(), WithinAbs(13. * (36. * 8. + 6. * 14.), 0.1));
        const auto half = build_design("intersection(){orca_linear_ramp(42,13,2,14,6); translate([-1,-1,-1]) cube([19,15,17]);}");
        CHECK_THAT(half.mesh.bounding_box().max.z(), WithinAbs(8., 0.001));
    }
    SECTION("The ramp may taper all the way to either end")
    {
        for (const auto* code : {"orca_linear_ramp(30,18,0,9);", "orca_linear_ramp(30,18,9,0);"}) {
            auto ramp = build_design(code);
            CHECK_THAT(ramp.mesh.volume(), WithinAbs(30. * 18. * 4.5, 0.1));
        }
    }
    SECTION("Bolt holes follow the specified pitch diameter and start angle")
    {
        const auto flange = build_design("orca_bolt_flange(52,7,18,36,3,5,90);");
        AI::DesignPartSpec spec;
        spec.size_mm = Slic3r::Vec3d(52, 52, 7);
        spec.holes.push_back({Slic3r::Vec3d(0., 0., 3.5), 'z', 18.});
        spec.holes.push_back({Slic3r::Vec3d(0., 18., 3.5), 'z', 5.});
        for (double x : {-15.58845727, 15.58845727})
            spec.holes.push_back({Slic3r::Vec3d(x, -9., 3.5), 'z', 5.});
        const auto checked = AI::check_design_part(flange.mesh, spec);
        INFO(checked.report.dump());
        CHECK(checked.passed);
    }
    SECTION("Zero pitch selects one centered cut and positive pitch separates two")
    {
        for (bool paired : {false, true}) {
            auto bar = build_design(paired ? "orca_slotted_bar([64,14,4],30,18,5);" : "orca_slotted_bar([64,14,4],0,18,5);");
            AI::DesignPartSpec spec;
            spec.size_mm = Slic3r::Vec3d(64, 14, 4);
            for (double x : paired ? std::vector<double>{-15., 15.} : std::vector<double>{0.}) {
                AI::DesignFeature slot;
                slot.kind      = "slot";
                slot.center_mm = Slic3r::Vec3d(x, 0., 2.);
                slot.length_mm = 18.;
                slot.width_mm  = 5.;
                spec.features.push_back(slot);
            }
            const auto checked = AI::check_design_part(bar.mesh, spec);
            INFO(checked.report.dump());
            CHECK(checked.passed);
            const double area = 13. * 5. + 3.14159265 * 2.5 * 2.5;
            CHECK_THAT(bar.mesh.volume(), WithinAbs(4. * (64. * 14. - (paired ? 2. : 1.) * area), 0.3));
        }
    }
    SECTION("Reject degenerate ramps, intersecting holes, excessive counts and missing webs")
    {
        for (const auto* code : {"orca_linear_ramp(40,12,0,0);", "orca_linear_ramp(40,12,7,0,4);",
                                 "orca_linear_ramp(40,12,7,10,40);", "orca_bolt_flange(pcd=54);",
                                 "orca_bolt_flange(bore=38);", "orca_bolt_flange(holes=32);",
                                 "orca_bolt_flange(holes=33,hole_d=1);", "orca_bolt_flange(holes=3.5);",
                                 "orca_slotted_bar(pitch=20);", "orca_slotted_bar(size=[66,12,4]);"}) {
            INFO(code);
            AI::OpenSCADRun run(code, OPENSCAD_TEST_EXECUTABLE, {}, false);
            const auto      result = run.take();
            CHECK_FALSE(result.ok);
            CHECK(result.messages.find("Assertion") != std::string::npos);
        }
    }
#endif
}
