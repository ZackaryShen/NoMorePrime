#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "libslic3r/AIGeneratedModel.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "slic3r/Utils/AIDesignBuild.hpp"
#include "slic3r/Utils/AIOpenSCAD.hpp"
#include "slic3r/Utils/AIPrintAssistantChat.hpp"
#include <chrono>
#include <thread>
#include <boost/filesystem/operations.hpp>

using namespace Slic3r;
namespace AI = Slic3r::AIPrintAssistant;
using json   = nlohmann::json;
using Catch::Matchers::WithinAbs;

namespace {
json arguments(const std::string& code, const std::string& object_id = {})
{
    return {{"name", "Bracket"}, {"code", code}, {"object_id", object_id}};
}

#ifdef OPENSCAD_TEST_EXECUTABLE
AI::OpenSCADRun::Result run_openscad(const std::string& code, std::optional<double> support_angle = {})
{
    AI::OpenSCADRun run(code, OPENSCAD_TEST_EXECUTABLE, support_angle);
    const auto      deadline = std::chrono::steady_clock::now() + std::chrono::seconds(150);
    while (!run.done() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return run.take();
}

size_t openscad_folders()
{
    const auto                folder = boost::filesystem::temp_directory_path() / "snapmaker-orca-openscad";
    boost::system::error_code error;
    size_t                    count = 0;
    for (boost::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        ++count;
    return count;
}
#endif
} // namespace

TEST_CASE("Assistant runs OpenSCAD and returns the mesh, a view and clean errors", "[AIPrintAssistant]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    const auto folders = openscad_folders();
    SECTION("Chooses the way up when it is given the support angle")
    {
        const std::string t = "translate([15, 0, 0]) cube([10, 10, 20]);\ntranslate([0, 0, 20]) cube([40, 10, 5]);\n";
        // Without the angle the run builds the mesh and nothing more.
        CHECK_FALSE(run_openscad(t).way);
        const auto result = run_openscad(t, 30.);
        INFO(result.error << "\n" << result.messages);
        REQUIRE(result.ok);
        REQUIRE(result.way);
        CHECK(result.way->turned);
        CHECK(result.way->reason == "needs_supports");
        CHECK_FALSE(result.way->chosen.supports);
        // The mesh itself comes back as the program drew it: the import turns it.
        CHECK_THAT(result.mesh.bounding_box().size().z(), WithinAbs(25., 1e-3));
        CHECK(result.way_seconds >= 0.);
    }
    SECTION("Builds a mesh")
    {
        const auto result = run_openscad("difference() {\n  cube([20, 10, 5]);\n  translate([10, 5, -1]) cylinder(d = 4, h = 10, $fn = 32);\n}\n"
                                         "echo(\"done\");\n");
        INFO(result.error << "\n" << result.messages);
        REQUIRE(result.ok);
        REQUIRE_FALSE(result.mesh.empty());
        const auto size = result.mesh.bounding_box().size();
        CHECK_THAT(size.x(), WithinAbs(20., 1e-3));
        CHECK_THAT(size.y(), WithinAbs(10., 1e-3));
        CHECK_THAT(size.z(), WithinAbs(5., 1e-3));
        CHECK(result.messages.find("ECHO: \"done\"") != std::string::npos);
        CHECK(result.messages.find("Fontconfig") == std::string::npos);
        CHECK(result.summary["geometry"]["dimensions"] == 3);
        // The rendered view needs OpenGL; when it exists it is a PNG.
        if (!result.view_png_base64.empty())
            CHECK(result.view_png_base64.rfind("iVBORw0KGgo", 0) == 0);
        CHECK(result.seconds > 0.);
    }
    SECTION("Reports errors without the temporary folder")
    {
        const auto result = run_openscad("cube(10");
        CHECK_FALSE(result.ok);
        CHECK(result.mesh.empty());
        CHECK(result.error.find("openscad_output") != std::string::npos);
        CHECK(result.messages.find("line ") != std::string::npos);
        CHECK(result.messages.find("snapmaker-orca-openscad") == std::string::npos);
    }
    SECTION("Rejects 2D results")
    {
        const auto result = run_openscad("square(10);");
        CHECK_FALSE(result.ok);
        CHECK(result.messages.find("not a 3D object") != std::string::npos);
    }
    SECTION("Stops when cancelled")
    {
        // 100 million empty iterations keep OpenSCAD busy for about 20 seconds without using memory.
        AI::OpenSCADRun run("x = [for (i = [0:999]) for (j = [0:999]) for (k = [0:99]) if (i < 0) 1];\necho(len(x));\ncube(1);",
                            OPENSCAD_TEST_EXECUTABLE);
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        CHECK_FALSE(run.done());
        const auto start = std::chrono::steady_clock::now();
        run.cancel();
        const auto result = run.take();
        CHECK(result.error == "Stopped by the user.");
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    }
    CHECK(openscad_folders() == folders);
#endif
}

TEST_CASE("Assistant OpenSCAD code cannot read files", "[AIPrintAssistant][fast]")
{
    const std::vector<std::string> reading = {"import(\"secret.stl\");",
                                              "include <lib.scad>\ncube(1);",
                                              "use<lib.scad>\ncube(1);",
                                              "surface(file = \"heights.dat\");",
                                              "linear_extrude(file = \"a.dxf\", height = 2);",
                                              "data = import(\"data.json\");",
                                              "import_stl(\"a.stl\");",
                                              "dxf_linear_extrude(\"a.dxf\");",
                                              "x = dxf_dim(\"a.dxf\", \"d\");"};
    for (size_t i = 0; i < reading.size(); ++i) {
        DYNAMIC_SECTION("Rejects " << reading[i]) { CHECK_THROWS(AI::check_openscad_code(reading[i])); }
    }
    // Comments and strings may mention them, and other identifiers may contain them.
    CHECK_NOTHROW(AI::check_openscad_code("// import(\"x.stl\")\n/* include <y> */\ntext(\"use import here\");\ncube(10);"));
    CHECK_NOTHROW(AI::check_openscad_code("s = \"quote \\\" import(\";\ncube(s == \"\" ? 1 : 2);"));
    CHECK_NOTHROW(AI::check_openscad_code("important = 3; profile_file = 2; user = 1; cube(important + profile_file + user);"));
    CHECK_THROWS(AI::check_openscad_code(""));
    CHECK_THROWS(AI::check_openscad_code(std::string(AI::MAX_OPENSCAD_CODE_BYTES + 1, ' ')));
    CHECK_THROWS(AI::check_openscad_code(std::string("cube(1);\0", 9)));
    // A string or comment that never ends cannot hide code from the check.
    CHECK_NOTHROW(AI::check_openscad_code("cube(1); /* unterminated"));
    CHECK_THROWS(AI::check_openscad_code("cube(1); import(\"a.stl\"); \"unterminated"));
}

TEST_CASE("Assistant generate_model arguments are validated", "[AIPrintAssistant][fast]")
{
    const auto request = AI::parse_generate_model({{"name", "  Phone\tstand "}, {"code", "cube(10);"}, {"object_id", ""}});
    CHECK(request.name == "Phone stand");
    CHECK(request.code == "cube(10);");
    CHECK(request.object_id.empty());
    CHECK(AI::parse_generate_model(arguments("cube(1);", "42")).object_id == "42");
    std::string accented;
    for (int i = 0; i < 64; ++i)
        accented += "\xC3\xA9";
    CHECK(AI::parse_generate_model({{"name", accented}, {"code", "cube(1);"}, {"object_id", ""}}).name == accented);
    CHECK_THROWS(AI::parse_generate_model({{"name", accented + "e"}, {"code", "cube(1);"}, {"object_id", ""}}));
    CHECK_THROWS(AI::parse_generate_model({{"name", " \t "}, {"code", "cube(1);"}, {"object_id", ""}}));
    CHECK_THROWS(AI::parse_generate_model(arguments("cube(1);", "4a")));
    CHECK_THROWS(AI::parse_generate_model({{"name", "Bracket"}, {"code", "cube(1);"}}));
    CHECK_THROWS(AI::parse_generate_model({{"name", "Bracket"}, {"code", 5}, {"object_id", ""}}));
    CHECK_THROWS(AI::parse_generate_model({{"name", "Bracket"}, {"code", "cube(1);"}, {"object_id", ""}, {"path", "x"}}));
    CHECK_THROWS(AI::parse_generate_model(arguments("import(\"a.stl\");")));
    CHECK_THROWS(AI::parse_generate_model(json::array()));
}

namespace {
json design_candidates(const std::string& alternative)
{
    auto input                = arguments("cube([19,12,6]);");
    input["alternative_code"] = alternative;
    input["design"]           = {{"parts", json::array({{{"part", ""}, {"size_mm", {20, 12, 6}}}})}};
    return input;
}

json repair_edits(const std::string& before, const std::string& after)
{
    return {{"edits", json::array({{{"old", before}, {"new", after}}})}};
}
} // namespace

TEST_CASE("Assistant alternative designs require one shared target for a new object", "[AIPrintAssistant][fast][AIDesignBuild]")
{
    auto input         = design_candidates("cube([20,12,6]);");
    const auto request = AI::parse_generate_model(input);
    CHECK(request.alternative_code == input["alternative_code"]);
    CHECK(request.design == input["design"]);
    SECTION("no specification") { input.erase("design"); }
    SECTION("identical alternative") { input["alternative_code"] = input["code"]; }
    SECTION("rebuild") { input["object_id"] = "42"; }
    SECTION("alternative subject to the same code checks") { input["alternative_code"] = "include <shape.scad>"; }
    SECTION("both programs must support the same part selector")
    {
        input["parts"] = {"base"};
        input["design"]["parts"][0]["part"] = "base";
        input["code"] = R"(part="all"; cube([19,12,6]);)";
    }
    CHECK_THROWS(AI::parse_generate_model(input));
}

TEST_CASE("Assistant bounds invalid generation or repair submissions separately from geometry failures", "[AIPrintAssistant][fast]")
{
    AI::DesignRepair repair;
    auto draft = AI::parse_generate_model(arguments("cube(1);"));
    json failed = {{"status", "needs_repair"}};
    repair.failed(draft, failed);
    json error = {{"message", "Invalid edit"}};
    repair.rejected(error);
    CHECK(repair.pending());
    CHECK(error.at("remaining_repairs") == 2);
    CHECK_FALSE(repair.exhausted());
    repair.rejected(error);
    CHECK_FALSE(repair.pending());
    CHECK(repair.exhausted());
    CHECK(error.at("remaining_repairs") == 0);
    CHECK_THROWS(repair.retry(repair_edits("cube(1)", "cube(2)")));
    repair.clear();
    CHECK_FALSE(repair.exhausted());
    repair.rejected(error);
    CHECK_FALSE(repair.exhausted());
}

TEST_CASE("Assistant repairs lock the target and stop after a repeated error or two repairs", "[AIPrintAssistant][fast][AIDesignBuild]")
{
    auto input        = arguments(R"(part="all"; width=19; cube([width,12,6]);)", "42");
    input["parts"]    = {"base"};
    input["design"]   = {{"parts", json::array({{{"part", "base"}, {"size_mm", {20, 12, 6}}}})}};
    const auto draft  = AI::parse_generate_model(input);
    const auto change = repair_edits("width=19", "width=18");
    AI::DesignRepair repair;
    CHECK_THROWS(repair.retry(change));
    const json problem = {{"status", "needs_repair"}, {"checks", json::array({{{"size_mm", {19, 12, 6}}}})}};
    auto       first   = problem;
    repair.failed(draft, first);
    REQUIRE(repair.pending());
    CHECK_FALSE(repair.exhausted());
    CHECK(first["remaining_repairs"] == 2);
    CHECK(first["imported"] == false);
    for (const auto* key : {"design", "object_id", "parts", "code", "alternative_code"}) {
        INFO(key);
        auto invalid = change;
        invalid[key] = nullptr;
        CHECK_THROWS(repair.retry(invalid));
    }
    CHECK_THROWS(repair.retry(repair_edits("width=19", "width=19")));
    CHECK_THROWS(repair.retry(repair_edits("width=19", "include <library.scad>")));
    const auto next = repair.retry(change);
    CHECK(next.object_id == draft.object_id);
    CHECK(next.name == draft.name);
    CHECK(next.parts == draft.parts);
    CHECK(next.design == draft.design);
    CHECK(next.code == R"(part="all"; width=18; cube([width,12,6]);)");

    SECTION("The same check fails again")
    {
        auto repeated = problem;
        repair.failed(next, repeated);
        CHECK(repeated["remaining_repairs"] == 0);
    }
    SECTION("Two successive repairs return different failures")
    {
        json second = {{"status", "needs_repair"}, {"checks", json::array({{{"size_mm", {18, 12, 6}}}})}};
        repair.failed(next, second);
        CHECK(second["remaining_repairs"] == 1);
        REQUIRE(repair.pending());
        const auto last = repair.retry(repair_edits("width=18", "width=17"));
        CHECK(last.code == R"(part="all"; width=17; cube([width,12,6]);)");
        CHECK(last.design == draft.design);
        json third = {{"status", "needs_repair"}, {"checks", json::array({{{"size_mm", {17, 12, 6}}}})}};
        repair.failed(last, third);
        CHECK(third["remaining_repairs"] == 0);
    }
    CHECK_FALSE(repair.pending());
    CHECK(repair.exhausted());
    CHECK_THROWS(repair.retry(change));
    repair.clear();
    CHECK_FALSE(repair.exhausted());
    CHECK_FALSE(repair.pending());
    auto fresh = problem;
    repair.failed(draft, fresh);
    CHECK(fresh["remaining_repairs"] == 2);
}

TEST_CASE("Assistant anchors explicit single-part measurements without guessing on ambiguous prompts", "[AIPrintAssistant][fast]")
{
    auto req = AI::parse_generate_model(arguments("cube(1);"));
    SECTION("A centered pocket has a required clear bore and depth") {
        AI::bind_design_dimensions(req, "Cut a centered 5.2 mm blind pocket 9 mm deep from the top.");
        REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        const auto& f = req.design.at("parts").at(0).at("features").at(0);
        CHECK(f.at("kind") == "pocket");
        CHECK(f.at("diameter_mm") == 5.2);
        CHECK(f.at("depth_mm") == 9.);
    }
    SECTION("The requested gap takes precedence over a self-reported target") {
        req.design = json::parse(R"({"parts":[{"part":"","features":[{"kind":"gap","width_mm":24,"axis":"y"}]}]})");
        AI::bind_design_dimensions(req, "Make a phone stand with an 11 mm cradle and two front stops.");
        REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        CHECK(req.design["parts"][0]["features"].size() == 1);
        CHECK(req.design["parts"][0]["features"][0]["width_mm"] == 11.);
    }
    SECTION("A full body target cannot be narrowed to a passing band") {
        req.design = json::parse(R"({"parts":[{"part":"","features":[{"kind":"cylinder","axis":"z",
                           "length_mm":1,"diameter_mm":10,"center_mm":[0,0,11.5],"tolerance_mm":0.8}]}]})");
        AI::bind_design_dimensions(req, "A 10 mm OD washer.");
        const auto& feature = req.design.at("parts").at(0).at("features").at(0);
        CHECK_FALSE(feature.contains("length_mm"));
        CHECK_FALSE(feature.contains("tolerance_mm"));
    }
    SECTION("Ambiguous, tapered or unspecified requests do not create targets") {
        for (const char* text : {"Spacer OD 8 mm or OD 10 mm", "Tapered spacer OD 8 mm", "Spacer, OD 8 cm",
                                 "Rectangular blind pocket 6 mm deep", "Make a pipe cradle, 20 mm deep."}) {
            AI::bind_design_dimensions(req, text);
            CHECK(req.design.is_null());
        }
    }
    SECTION("A transverse cable opening is independent of the cradle depth") {
        req.design = json::parse(R"({"parts":[{"part":"","features":[{"kind":"gap","width_mm":16,"axis":"x"}]}]})");
        AI::bind_design_dimensions(req, "A stand with a 13 mm cradle and raised front stops.");
        REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        const auto& features = req.design.at("parts").at(0).at("features");
        REQUIRE(features.size() == 2);
        CHECK(features[0].at("width_mm") == 16.);
        CHECK(features[1].at("axis") == "y");
        CHECK(features[1].at("width_mm") == 13.);
    }
    SECTION("Existing designs retain their stored resolution") {
        auto edit = AI::parse_generate_model(arguments("cylinder(d=8,h=3);", "4"));
        AI::bind_design_dimensions(edit, "Spacer OD 8 mm");
        CHECK(edit.code == "cylinder(d=8,h=3);");
        CHECK(edit.design.is_null());
    }
}

TEST_CASE("Explicit band profiles are shared by the client and the mesh checker", "[AIPrintAssistant][fast]")
{
    const json stair = {{"kind", "steps"}, {"axis", "x"}, {"up", "z"}, {"lengths_mm", {12,12,12}}, {"heights_mm", {3,9,13}}};
    CHECK(AI::design_profile_target("Make a stair gauge, each step 12 mm long, heights 3, 9 and 13 mm.") == stair);
    CHECK(AI::design_profile_target("做一个台阶量块，每段长 12 毫米，各段顶面距同一底面的高度依次为 3、9、13 毫米。") == stair);
    const auto shaft = AI::design_profile_target("Make a shaft with diameters 12, 24, 16 mm and lengths 6, 18, 5 mm.");
    CHECK(shaft.at("diameters_mm") == json::array({12,24,16}));
    CHECK(shaft.at("lengths_mm") == json::array({6,18,5}));
    const auto flange = AI::design_profile_target("Flanged bushing. Flange OD 32 mm, thickness 5 mm, barrel OD 18 mm, total length 26 mm.");
    CHECK(flange.at("diameters_mm") == json::array({32,18}));
    CHECK(flange.at("lengths_mm") == json::array({5,21}));
    for (const char* text : {"Make stairs, each step 10 mm, heights 4, 8 or 10 mm.",
                             "Steps, lengths 4,5 mm and heights 2,3,4 mm", "Step heights 6/9/12 inches, each step 8 mm",
                             "Shaft, diameters 9/8 mm, lengths 12 mm", "Make a tapered flanged bush", "Printer settings for a clip",
                             "Three steps with heights 5, 10, 15 mm, each 20 mm wide. Total length 45 mm.",
                             "A stepped shaft parallel to X with diameters 20, 12 mm and lengths 5, 15 mm.",
                             "A step block with heights 5, 9 mm, each run 10 mm long and a hole in the lower step.",
                             "Make stairs, heights 3, 9, 9 mm, each step 5 mm", "Make an open clip for a 4 mm cable with 2 mm wall and 6 mm opening"}) {
        INFO(text);
        CHECK(AI::design_profile_target(text).empty());
    }
    const std::string prompt = "Make a stair gauge, each step 12 mm long, heights 3, 9 and 13 mm.";
    auto req = AI::parse_generate_model(arguments("cube(1);"));
    auto wrong = stair;
    wrong["heights_mm"][1] = 8;
    req.design = {{"parts", json::array({{{"part", ""}, {"features", json::array({wrong})}}})}};
    AI::bind_design_dimensions(req, prompt);
    REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
    CHECK(req.design["parts"][0]["features"] == json::array({stair}));
    auto other_axis = stair;
    other_axis["axis"] = "y";
    req.design["parts"][0]["features"] = json::array({other_axis});
    AI::bind_design_dimensions(req, prompt);
    CHECK(req.design["parts"][0]["features"] == json::array({other_axis}));

    const auto turn = AI::chat_turn_message(AI::Provider::OpenRouter, prompt, {}, nullptr, json::object(), "en_US");
    const auto text = turn["content"].back()["text"].get<std::string>();
    const auto context = json::parse(text.substr(text.find('{')));
    CHECK(context.at("profile_target") == stair);
    CHECK(context.at("design_components")[0].at("name") == "orca_step_block");
    const auto general = AI::chat_turn_message(AI::Provider::OpenRouter, "How do I reduce stringing?", {}, nullptr);
    CHECK(general.dump().find("design_components") == std::string::npos);
    CHECK(general.dump().find("profile_target") == std::string::npos);
}

TEST_CASE("Assistant separates prompt dimensions from conflicting measurement declarations", "[AIPrintAssistant][fast]")
{
    auto req = AI::parse_generate_model(arguments("cube(1);"));
    SECTION("A through bore is not a second outer cylinder")
    {
        req.design = json::parse(R"({"parts":[{"part":"","size_mm":[12,12,16],"features":[
            {"kind":"cylinder","axis":"z","diameter_mm":12,"length_mm":16},
            {"kind":"cylinder","axis":"z","diameter_mm":4.2,"length_mm":16}]}]})");
        AI::bind_design_dimensions(req, "A 16 mm spacer, OD 12 mm, with a 4.2 mm through bore.");
        REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        const auto& f = req.design.at("parts")[0].at("features");
        REQUIRE(f.size() == 2);
        CHECK(f[0].at("kind") == "cylinder");
        CHECK(f[1].at("kind") == "bore");
        CHECK(f[1].at("diameter_mm") == 4.2);
        CHECK(req.measurement_sources.at("from_prompt").size() == 2);
        CHECK(req.measurement_sources.at("corrected_probes").at(0).at("original").at("kind") == "cylinder");
    }
    SECTION("A wrong declared bore cannot override a single explicit through diameter")
    {
        req.design = json::parse(R"({"parts":[{"part":"","holes":[{"axis":"z","center_mm":[0,0,6],
                            "diameter_mm":3.8,"tolerance_mm":4}]}]})");
        AI::bind_design_dimensions(req, "Spacer OD 10 mm with a 3.4 mm through bore.");
        auto& h = req.design["parts"][0]["holes"][0];
        CHECK(h.at("diameter_mm") == 3.4);
        CHECK(h.at("tolerance_mm") == 0.1);
    }
    SECTION("A duplicated feature tracks the bound bore and preserves the tighter tolerance")
    {
        req.design = json::parse(R"({"parts":[{"part":"","holes":[{"axis":"z","center_mm":[0,0,6],"diameter_mm":4}],
            "features":[{"kind":"cylinder","axis":"z","center_mm":[0,0,6],"diameter_mm":4,"tolerance_mm":0.05}]}]})");
        AI::bind_design_dimensions(req, "Spacer OD 10 mm with a 3.4 mm through bore.");
        const auto& p = req.design.at("parts").at(0);
        CHECK(p.at("features").at(0).at("kind") == "bore");
        CHECK(p.at("features").at(0).at("diameter_mm") == 3.4);
        CHECK(p.at("features").at(0).at("tolerance_mm") == 0.05);
        CHECK(p.at("holes").at(0).at("diameter_mm") == 3.4);
    }
    SECTION("A common pin hole requires measurements of both ears")
    {
        req.design = json::parse(R"({"parts":[{"part":"","holes":[{"axis":"x","center_mm":[4.5,8,27],"diameter_mm":8}]}]})");
        AI::bind_design_dimensions(req, "Give both ears a common 8 mm pin hole.");
        REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        CHECK(req.design.at("parts").at(0).at("holes").at(0).at("paired") == true);
    }
    SECTION("An off-axis request does not acquire a centered bore")
    {
        AI::bind_design_dimensions(req, "Spacer OD 10 mm with an offset 3 mm through bore.");
        CHECK(req.design.at("parts")[0].at("features").size() == 1);
    }
    SECTION("A matching through-window permits transverse checks but a square is ambiguous")
    {
        const auto initial = json::parse(R"({"parts":[{"part":"","features":[
            {"kind":"window","axis":"x","along":"y","length_mm":18,"width_mm":11,"center_mm":[22,10,9]},
            {"kind":"gap","axis":"x","center_mm":[22,10,9],"width_mm":18},
            {"kind":"gap","axis":"x","center_mm":[22,10,9],"width_mm":11},
            {"kind":"gap","axis":"x","center_mm":[22,10,7],"width_mm":11}]}]})");
        for (int type : {0, 1, 2}) {
            req.design = initial;
            auto& probes = req.design["parts"][0]["features"];
            if (type == 1) probes[0]["depth_mm"] = 4;
            if (type == 2) probes[0]["width_mm"] = 18;
            AI::bind_design_dimensions(req, "Make a hollow rectangular bar.");
            CHECK(probes[1].at("axis") == (type ? "x" : "y"));
            CHECK(probes[2].at("axis") == (type ? "x" : "z"));
            CHECK(probes[3].at("axis") == "x");
            REQUIRE_NOTHROW(AI::validate_design(req.design, {}));
        }
    }
    SECTION("Only exact duplicate through holes can reclassify an exterior probe")
    {
        req.design = json::parse(R"({"parts":[{"part":"","size_mm":[30,16,24],
            "holes":[{"axis":"x","diameter_mm":6.4,"center_mm":[15,8,16]}],
            "features":[{"axis":"x","kind":"cylinder","diameter_mm":6.4,"length_mm":30,"center_mm":[15,8,16]},
                        {"axis":"x","kind":"cylinder","diameter_mm":6.4,"length_mm":7,"center_mm":[15,8,16]},
                        {"axis":"x","kind":"cylinder","diameter_mm":6.4,"length_mm":30,"center_mm":[15,8,14]}]}]})");
        AI::bind_design_dimensions(req, "A cross-drilled block with a through hole along X.");
        const auto& probes = req.design.at("parts")[0].at("features");
        CHECK(probes[0].at("kind") == "bore");
        CHECK(probes[1].at("kind") == "cylinder");
        CHECK(probes[2].at("kind") == "cylinder");
    }
    SECTION("Profile tolerance follows the user, and the component parameters use the axial length")
    {
        const std::string prompt = "Make an open clip for a 9 mm cable, 2 mm wall, 5 mm opening and 15 mm axial length.";
        auto feature = AI::design_profile_target(prompt);
        feature["tolerance_mm"] = 8.;
        req.design = {{"parts", json::array({{{"part", ""}, {"features", json::array({feature})}}})}};
        AI::bind_design_dimensions(req, prompt);
        CHECK_FALSE(req.design.at("parts")[0].at("features")[0].contains("tolerance_mm"));
        const auto advice = AI::design_measurement_hints(prompt);
        const auto& args = advice.at("orca_cable_clip");
        CHECK(args.at("d") == 9.);
        CHECK(args.at("gap") == 5.);
        CHECK(args.at("width") == 15.);
        CHECK(AI::design_measurement_hints("What's wrong with this print?").empty());
    }
}

TEST_CASE("Probe repair changes instrumentation without editing code or existing models", "[AIPrintAssistant][fast]")
{
    auto request = AI::parse_generate_model(arguments("cube(10);"));
    request.design = json::parse(R"({"parts":[{"part":"","size_mm":[10,10,10],
        "holes":[{"axis":"y","diameter_mm":4,"center_mm":[5,5,5]}],
        "features":[{"kind":"gap","axis":"x","width_mm":3}]}]})");
    const auto rejected = json::parse(R"({"status":"needs_repair","checks":[{"part":"","mesh_valid":true,
        "issues":[{"code":"hole_not_enclosed","hole":0},{"code":"gap_unmeasurable","feature":0}]}]})");
    auto result = rejected;
    AI::DesignRepair repair;
    const auto hole = json::parse(R"({"probe":{"part":"","hole":0,"center_mm":[5,1,5]}})");
    const auto gap = json::parse(R"({"probe":{"part":"","feature":0,"center_mm":[5,4,2]}})");
    SECTION("Only one listed correction and one code edit can be made")
    {
        repair.failed(request, result);
        REQUIRE(result.at("probe_options").size() == 2);
        auto invalid = hole;
        invalid["probe"]["center_mm"][0] = 4;
        CHECK_THROWS(repair.retry(invalid));
        invalid = hole;
        invalid["probe"]["diameter_mm"] = 3.5;
        CHECK_THROWS(repair.retry(invalid));
        invalid = gap;
        invalid["probe"]["center_mm"][0] = "bad";
        CHECK_THROWS(repair.retry(invalid));
        invalid = hole;
        invalid["edits"] = json::array();
        CHECK_THROWS(repair.retry(invalid));
        const auto retry = repair.retry(hole);
        CHECK(retry.code == request.code);
        auto expected = request.design;
        expected["parts"][0]["holes"][0]["center_mm"][1] = 1;
        CHECK(retry.design == expected);
        auto more = rejected;
        more["checks"][0]["issues"].erase(0);
        repair.failed(retry, more);
        CHECK(more.at("remaining_repairs") == 1);
        CHECK_FALSE(more.contains("probe_options"));
        CHECK_THROWS(repair.retry(gap));
        auto last = repair.retry(repair_edits("cube(10)", "cube(11)"));
        CHECK(last.design == expected);
        auto final_problem = rejected;
        repair.failed(last, final_problem);
        CHECK(repair.exhausted());
    }
    SECTION("A failed inferred gap can receive a first center, but never a new size")
    {
        repair.failed(request, result);
        auto changed = repair.retry(gap);
        auto expected = request.design;
        expected["parts"][0]["features"][0]["center_mm"] = {5,4,2};
        CHECK(changed.design == expected);
    }
    SECTION("A measured mismatch, user-bound gap or previous object cannot be retargeted")
    {
        result["checks"][0]["issues"][0]["code"] = "hole_diameter";
        request.measurement_sources["from_prompt"] = json::array({request.design.at("parts")[0]["features"][0]});
        repair.failed(request, result);
        CHECK_FALSE(result.contains("probe_options"));
        CHECK_THROWS(repair.retry(hole));
        CHECK_THROWS(repair.retry(gap));
        repair.clear();
        request.object_id = "25";
        result = rejected;
        repair.failed(request, result);
        CHECK_FALSE(result.contains("probe_options"));
        CHECK_THROWS(repair.retry(hole));
    }
}

TEST_CASE("Source contracts distinguish an overall size from the dimensions of a cut", "[AIPrintAssistant][fast][AISource]")
{
    const auto single = [](const std::string& text) { return AI::source_design_contract(text, {}).at("parts")[0]; };
    for (const char* text : {"Make a phone stand 70 mm wide and 80 mm high with a 10 mm deep cable slot.",
                             "A 14 x 8 mm section twisted over 30 mm.", "The blank is 52 by 20 by 6 mm.",
                             "Use overall size 22x20x3 mm or overall size 20x17x2 mm.",
                             "Use an overall size of approximately 2 x 4 x 6 mm."})
        CHECK_FALSE(single(text).contains("size_mm"));
    CHECK(single("Make a stand 72 mm wide, 50 mm deep and 70 mm tall.").at("size_mm") == json::array({72,50,70}));
    CHECK(single("外形尺寸为20×34×18毫米。").at("size_mm") == json::array({20,34,18}));
    const auto pair = AI::source_design_contract("Make a box and lid with overall size 25 by 40 by 10 mm.", {"case","cover"});
    CHECK(pair["parts"].size() == 2);
    CHECK_FALSE(pair["parts"][0].contains("size_mm"));
    CHECK(AI::source_design_contract("Make a support-free part.", {}).at("support_free") == true);
    CHECK_FALSE(AI::source_design_contract("Print without supports if possible.", {}).contains("support_free"));
}

TEST_CASE("Decorated bodies retain independent structural and finished sizes", "[AIPrintAssistant][fast][AICreative]")
{
    const std::string square = "做一个直壁方盒，盒身外边长 48 毫米，高 35 毫米。侧面有凸起的装饰。";
    const auto single = [](const std::string& prompt) { return AI::source_design_contract(prompt, {}).at("parts")[0]; };
    const auto target = single(square);
    CHECK(target.at("body_size_mm") == json::array({48,48,0}));
    CHECK(target.at("size_mm") == json::array({0,0,35}));
    const auto dual = single("Make a box with a raised band, body size 70 x 35 x 30 mm, overall size 74 x 39 x 30 mm.");
    CHECK(dual.at("body_size_mm") == json::array({70,35,30}));
    CHECK(dual.at("size_mm") == json::array({74,39,30}));
    for (const char* text : {"Make a body size 70 x 35 x 30 mm.", "Make a round pot with raised petals 64 mm across.",
                             "Make a tapered body size 70 x 35 x 30 mm with raised bands.",
                             "Make a raised logo. Body size 10 x 12 x 14 mm or body size 20 x 24 x 28 mm.",
                             "做一个方盒，盒身外边长约 48 毫米，有凸起的装饰。"})
        CHECK_FALSE(single(text).contains("body_size_mm"));

    auto args = arguments("cube([48,48,35]);");
    args["design"] = {{"parts", json::array({{{"part",""}, {"size_mm", {48,48,35}}}})}};
    AI::DesignRepair repair;
    const auto inferred = repair.parse_new(args, square);
    CHECK(inferred.design.at("parts")[0] == target);
    CHECK(repair.parse_new(args, square + "整体尺寸为48×48×35毫米。").design["parts"][0]["size_mm"] == json::array({48,48,35}));
    args["design"]["parts"][0]["size_mm"] = {0,0,0};
    CHECK(repair.parse_new(args, square + "整体尺寸为52×52×35毫米。").design["parts"][0]["size_mm"] == json::array({52,52,35}));
    args["object_id"] = "23";
    CHECK(repair.parse_new(args, square).design == args["design"]);

    args["object_id"] = "";
    args["design"]["parts"][0] = dual;
    args["design"]["parts"][0]["solids"] = -1;
    REQUIRE_THROWS(repair.parse_new(args, "Make a decorated box."));
    auto weakened = dual;
    weakened.erase("body_size_mm");
    CHECK_THROWS(repair.retry({{"design", {{"parts", json::array({weakened})}}}}));
    CHECK_NOTHROW(repair.retry({{"design", {{"parts", json::array({dual})}}}}));
}

TEST_CASE("Only actionable pre-import evidence warrants a model repair", "[AIPrintAssistant][fast][AISource]")
{
    json report = {{"status", "failed"}, {"message", "The operation timed out."}, {"openscad_output", "partial output"}};
    CHECK_FALSE(AI::source_repair_needed(report));
    report["message"] = "OpenSCAD could not build the model. Fix the code.";
    CHECK(AI::source_repair_needed(report));
    report = {{"status", "needs_repair"}, {"checks", json::array({{{"issues",json::array()}}})}};
    auto& issues = report["checks"][0]["issues"];
    issues.push_back({{"code","feature_limit"}});
    issues.push_back({{"code","gap_unmeasurable"},{"severity","review"}});
    CHECK_FALSE(AI::source_repair_needed(report));
    issues.push_back({{"code","size_mismatch"}});
    CHECK(AI::source_repair_needed(report));
    report["imported"] = true;
    CHECK_FALSE(AI::source_repair_needed(report));
}

TEST_CASE("Fixing an invalid initial check retains code and rebinds prompt dimensions", "[AIPrintAssistant][fast]")
{
    AI::DesignRepair repair;
    auto args = arguments("cylinder(d=20, h=10);");
    const json part = {{"part",""}, {"size_mm", {20,20,10}}};
    args["design"] = {{"parts", json::array({part})}};
    args["design"]["parts"][0]["features"] = json::array({{{"kind","mistyped"}, {"axis","z"}}});
    const std::string prompt = "Make a cylindrical spacer, OD 20 mm.";
    REQUIRE_THROWS(repair.parse_new(args, prompt));
    REQUIRE(repair.needs_specification());
    json feedback;
    repair.rejected(feedback);
    CHECK(feedback.at("repair_kind") == "specification");
    json corrected = {{"design", {{"parts", json::array({part})}}}};
    auto changed = corrected;
    changed["design"]["parts"][0]["size_mm"] = {10,10,10};
    CHECK_THROWS(repair.retry(changed));
    CHECK_THROWS(repair.retry(repair_edits("20","10")));
    for (const char* field : {"tolerance_mm", "solids"}) {
        changed = corrected;
        changed["design"]["parts"][0][field] = 2;
        CHECK_THROWS(repair.retry(changed));
    }
    auto fixed = repair.retry(corrected);
    CHECK(fixed.code.find("cylinder(d=20, h=10);") == 0);
    CHECK(fixed.measurement_sources.at("specification_repaired") == true);
    CHECK(fixed.design.at("parts")[0].at("features")[0].at("diameter_mm") == 20);
    CHECK_FALSE(repair.needs_specification());
    CHECK_THROWS(repair.retry(corrected));
    repair.clear();
    // Zero leaves an axis unconstrained. Merge compatible duplicate
    // descriptions, without permitting a smaller extent to replace a target.
    auto duplicate = arguments("cube([20,12,8]);");
    auto merged = corrected;
    merged["design"]["parts"][0]["size_mm"] = {20,12,8};
    duplicate["design"] = merged.at("design");
    duplicate["design"]["parts"].push_back({{"part",""}, {"size_mm",{0,0,8}}, {"solids",1}, {"tolerance_mm",0.2}});
    REQUIRE_THROWS(repair.parse_new(duplicate, "Make one 20 by 12 by 8 mm block."));
    auto altered = merged;
    altered["design"]["parts"][0]["size_mm"] = {20,12,0};
    CHECK_THROWS(repair.retry(altered));
    CHECK(repair.retry(merged).code == "cube([20,12,8]);");
    repair.clear();
    duplicate["design"]["parts"][1]["size_mm"] = {0,0,9};
    REQUIRE_THROWS(repair.parse_new(duplicate, "Make one 20 by 12 by 8 mm block."));
    CHECK_THROWS(repair.retry(merged));
    repair.clear();
    // An invalid feature cannot authorize removing a valid one.
    auto siblings = args;
    const json window = {{"kind","window"}, {"axis","z"}, {"along","x"}, {"length_mm",6}, {"width_mm",4}};
    siblings["design"]["parts"][0]["features"].push_back(window);
    REQUIRE_THROWS(repair.parse_new(siblings, prompt));
    CHECK_THROWS(repair.retry(corrected));
    auto retain = corrected;
    retain["design"]["parts"][0]["features"] = json::array({window});
    CHECK_NOTHROW(repair.retry(retain));
    repair.clear();
    auto missing = corrected;
    missing["design"]["parts"][0]["holes"] = json::array({{{"axis","z"}, {"diameter_mm",4}}});
    auto bad_hole = arguments("cylinder(d=20,h=10);");
    bad_hole["design"] = missing["design"];
    REQUIRE_THROWS(repair.parse_new(bad_hole, prompt));
    missing["design"]["parts"][0]["holes"][0]["center_mm"] = {0,0,5};
    CHECK_NOTHROW(repair.retry(missing));
    repair.clear();
    auto single = args;
    single["design"] = corrected.at("design");
    single["design"]["assembly"] = {{"placements", json::array({{{"part", "external"}}})}};
    CHECK_THROWS(repair.parse_new(single, prompt));
    REQUIRE(repair.needs_specification());
    CHECK_NOTHROW(repair.retry(corrected));
    repair.clear();
    single["design"]["support_free"] = true;
    CHECK_THROWS(repair.parse_new(single, prompt));
    REQUIRE(repair.needs_specification());
    CHECK_THROWS(repair.retry(corrected));
    repair.clear();
    auto invalid = args;
    invalid["code"] = "import(\"other.stl\");";
    CHECK_THROWS(repair.parse_new(invalid, prompt));
    CHECK_FALSE(repair.pending());
    args["object_id"] = "11";
    CHECK_THROWS(repair.parse_new(args, prompt));
    CHECK_FALSE(repair.pending());
}

TEST_CASE("A through-cut target does not borrow dimensions or a direction from a different feature", "[AIPrintAssistant][fast]")
{
    const auto targets = [](const std::string& prompt) {
        auto r = AI::parse_generate_model(arguments("cube(8);"));
        AI::bind_design_dimensions(r, prompt);
        return r.measurement_sources;
    };
    const auto pair = targets("Make two obround through slots vertically along Z. Each slot is 4 mm wide and 18 mm long.");
    REQUIRE(pair.contains("through_openings"));
    CHECK(pair.at("through_openings").at("z").at("minimum_count") == 2);
    CHECK(pair.at("through_openings").at("z").at("length_mm") == 18.);
    CHECK(targets("Make four vertical 5 mm through holes.")["through_openings"]["z"]["minimum_count"] == 4);
    CHECK(targets("创建垂直直径为5毫米的通孔。")["through_openings"]["z"]["width_mm"] == 5.);
    for (const char* prompt : {"Make a vertical wall with a 10 mm through hole.",
                               "Make a blind rectangular pocket 12 mm long and 5 mm wide.",
                               "Make a 60 mm long rail 10 mm wide with vertical obround through slots.",
                               "Make one 3 mm vertical through hole and one 4 mm vertical through hole.",
                               "Make a 3 mm through hole at an angle.", "Make a 4-6 mm vertical through hole.",
                               "Make a minimum 4 mm vertical through hole.", "Make an approximately 5 mm vertical through hole."}) {
        INFO(prompt);
        CHECK_FALSE(targets(prompt).contains("through_openings"));
    }
}

TEST_CASE("Assistant builds and compares real OpenSCAD drafts before import", "[AIPrintAssistant][AIDesignBuild]")
{
#ifndef OPENSCAD_TEST_EXECUTABLE
    SKIP("The bundled OpenSCAD is not in the build folder.");
#else
    const auto build = [](const AI::GenerateModelRequest& request, bool visual) {
        AI::DesignBuild worker(request, DynamicPrintConfig::full_print_config(), Vec3d(220, 220, 220), OPENSCAD_TEST_EXECUTABLE, visual);
        return worker.take();
    };
    SECTION("Applied tiles can extend past a measured body but cannot hide an undersized box")
    {
        const std::string prompt = "Make a planter. The box itself is 60 by 40 by 35 mm before adding the raised tiles.";
        const std::string code =
            "translate([12,-52,3]) union(){"
            "difference(){cube([60,40,35]); translate([3,3,4])cube([54,34,32]);}"
            "for(x=[-2,59])for(y=[7,25])translate([x,y,12])cube([3,8,8]);}";
        auto args = arguments(code);
        args["design"] = AI::source_design_contract(prompt, {});
        AI::DesignRepair repair;
        auto draft = repair.parse_new(args, prompt);
        auto ok = build(draft, true);
        INFO(ok.report.dump());
        REQUIRE(ok.ok);
        REQUIRE_FALSE(ok.view.empty());
        CHECK(ok.report.at("top_view") == true);
        const auto& measured = ok.report.at("checks")[0];
        CHECK(measured.at("size_mm") == json::array({64,40,35}));
        CHECK(measured.at("body_size_mm") == json::array({60,40,35}));

        draft.design["parts"][0]["size_mm"] = {60,40,35};
        auto too_large = build(draft, false);
        REQUIRE_FALSE(too_large.ok);
        CHECK(too_large.report.at("checks")[0].at("issues")[0].at("code") == "size_mismatch");

        draft.design["parts"][0]["size_mm"] = {64,40,35};
        draft.code = "union(){cube([58,40,35]); for(x=[-3,57])translate([x,12,12])cube([4,8,8]);}";
        auto wrong = build(draft, false);
        REQUIRE_FALSE(wrong.ok);
        CHECK(wrong.report.at("checks")[0].at("size_mm") == json::array({64,40,35}));
        CHECK(wrong.report.at("checks")[0].at("issues")[0].at("code") == "body_size_mismatch");
        CHECK(AI::source_repair_needed(wrong.report));
    }
    SECTION("A stepped belt outside the walls does not obscure the height of an open rim")
    {
        const std::string prompt = "Make a rectangular planter with a raised belt. Body size 80 x 40 x 32 mm.";
        const std::string code =
            "difference(){union(){cube([80,40,32]);"
            "translate([-2,-2,13])cube([84,44,6]);translate([-3,-3,15])cube([86,46,2]);}"
            "translate([3,3,4])cube([74,34,30]);}";
        auto args = arguments(code);
        args["design"] = AI::source_design_contract(prompt, {});
        AI::DesignRepair repair;
        auto draft = repair.parse_new(args, prompt);
        auto ok = build(draft, false);
        INFO(ok.report.dump());
        REQUIRE(ok.ok);
        CHECK(ok.report.at("checks")[0].at("body_size_mm") == json::array({80,40,32}));
        draft.design["parts"][0]["body_size_mm"][2] = 31.;
        auto wrong = build(draft, false);
        REQUIRE_FALSE(wrong.ok);
        CHECK(wrong.report.at("checks")[0].at("issues")[0].at("code") == "body_size_mismatch");
    }
    SECTION("A provably inverted solid is repaired before the first Boolean render")
    {
        const std::string bad = "[[2,1,0],[1,3,0],[3,2,0],[2,3,1]]";
        const std::string good = "[[0,1,2],[0,3,1],[0,2,3],[1,3,2]]";
        const std::string code = "difference(){polyhedron([[0,0,0],[12,0,0],[0,12,0],[0,0,12]]," + bad +
                                 ");translate([2,2,-1]) cylinder(d=1,h=16);}";
        AI::DesignRepair repair;
        auto draft = repair.parse_new(arguments(code), "Make a 12 mm tetrahedron with a hole.");
        auto rejected = build(draft, false);
        CHECK_FALSE(rejected.ok);
        REQUIRE(rejected.report.at("checks").at(0).at("stage") == "before_render");
        CHECK(rejected.outcomes.empty());
        CHECK(AI::source_repair_needed(rejected.report));
        repair.failed(draft, rejected.report);
        CHECK(build(repair.retry(repair_edits(bad, good)), false).ok);
    }
    SECTION("Measured opening profiles are independent of coordinate origin and the roof slope")
    {
        const std::string prompt = "Make a ramp with two obround through slots vertically. Each is 4 mm wide and 16 mm long.";
        const std::string code = "difference(){orca_linear_ramp(70,30,4,22);"
                                 "for(x=[17,50]) translate([x,15,12]) rotate([0,0,62]) orca_obround_slot(16,4,50);}";
        AI::DesignRepair repair;
        auto args = arguments(code);
        args["design"] = AI::source_design_contract(prompt, {});
        const auto request = repair.parse_new(args, prompt);
        auto ok = build(request, false);
        INFO(ok.report.dump());
        REQUIRE(ok.ok);
        CHECK(ok.report["checks"][0]["through_openings"]["z"]["matched"] == 2);
        auto wrong = request;
        wrong.code = "difference(){cube([70,30,6]);translate([22,15,0]) orca_obround_slot(16,4,20);}";
        auto missing = build(wrong, false);
        CHECK_FALSE(missing.ok);
        CHECK(AI::source_repair_needed(missing.report));
        CHECK(missing.report["checks"][0]["through_openings"]["z"]["matched"] == 1);
    }
    SECTION("Cut shape, depth, and count are checked even with no feature declarations")
    {
        AI::DesignRepair repair;
        const auto validate = [&](const std::string& cutter, const std::string& prompt) {
            auto args = arguments("difference(){cube([28,40,4]);translate([15,12,-1]) " + cutter + "}");
            args["design"] = AI::source_design_contract(prompt, {});
            return build(repair.parse_new(args, prompt), false).ok;
        };
        const std::string window = "Build a plate with one vertical rectangular through window 6 mm wide and 14 mm long.";
        CHECK(validate("cube([6,14,7]);", window));
        CHECK_FALSE(validate("cube([6,14,3]);", window));
        CHECK_FALSE(validate("cube([5,14,7]);", window));
        CHECK_FALSE(validate("cube([6,14,7]);", "Make a vertical obround through slot 6 mm wide and 14 mm long."));
        CHECK(validate("cylinder(d=6,h=7,$fn=64);", "Make a 6 mm vertical through hole."));
        CHECK_FALSE(validate("cube([6,6,7]);", "Make a 6 mm vertical through hole."));
    }
    SECTION("Bores in different directions have independent projected diameters")
    {
        AI::DesignRepair repair;
        auto args = arguments("difference(){cube([30,22,18]); translate([-1,11,12]) rotate([0,90,0]) cylinder(d=5,h=32,$fn=48);"
                              "translate([9,23,4]) rotate([90,0,0]) cylinder(d=4,h=24,$fn=48);}");
        const std::string prompt = "Drill a 5 mm through bore along X and a 4 mm through hole parallel to Y.";
        args["design"] = AI::source_design_contract(prompt, {});
        auto request = repair.parse_new(args, prompt);
        auto ok = build(request, false);
        INFO(ok.report.dump());
        REQUIRE(ok.ok);
        auto& checks = ok.report.at("checks").at(0).at("through_openings");
        REQUIRE(checks.at("x").at("matched") == 1);
        CHECK(checks.at("y").at("matched") == 1);
        request.code = "cube([30,22,18]);";
        CHECK_FALSE(build(request, false).ok);
    }
    SECTION("An inferred lid fit is sampled and reported without blocking or buying a repair")
    {
        const std::string code =
            "part=\"all\"; if(part==\"box\") orca_rounded_box([50,28,20],2,2);"
            "else orca_rounded_box([54.6,32.6,7],4.3,2);";
        const auto fit = [&](const std::string& prompt) {
            AI::DesignRepair repair;
            auto args = arguments(code);
            args["parts"] = {"box", "lid"};
            args["design"] = AI::source_design_contract(prompt, {"box", "lid"});
            return build(repair.parse_new(args, prompt), false);
        };
        auto good = fit("Make a box and lid with 0.3 mm clearance per side.");
        INFO(good.report.dump());
        REQUIRE(good.ok);
        CHECK(good.report["assembly"]["wall_clearance"]["status"] == "matches_samples");
        auto narrow = fit("Make a box and lid with a gap of 0.5 mm each side.");
        CHECK(narrow.ok);
        CHECK(narrow.report["status"] == "needs_review");
        CHECK(narrow.report["assembly"]["wall_clearance"]["status"] == "review");
        CHECK_FALSE(AI::source_repair_needed(narrow.report));
        CHECK_FALSE(fit("Make a box with a 2 mm base.").report["assembly"].contains("wall_clearance"));
    }
    SECTION("Source-only drafts are measured independently and repaired against the original request")
    {
        const std::string prompt = "Make a part of overall size 25 by 12 by 6 mm.";
        auto args = arguments("cube([24,12,6]);");
        args["design"] = AI::source_design_contract(prompt, {});
        AI::DesignRepair repair;
        auto request = repair.parse_new(args, prompt);
        auto wrong = build(request, false);
        REQUIRE_FALSE(wrong.ok);
        REQUIRE(AI::source_repair_needed(wrong.report));
        repair.failed(request, wrong.report);
        const auto corrected = repair.retry(repair_edits("24", "25"));
        CHECK(corrected.design == request.design);
        CHECK(build(corrected, false).ok);
    }
    SECTION("A source program cannot substitute a wrong bore or a disconnected model")
    {
        AI::DesignRepair repair;
        const std::string prompt = "Make a cylindrical spacer, OD 12 mm, with a 4 mm through bore.";
        auto args = arguments("difference(){cylinder(d=12,h=10,$fn=96);translate([0,0,-1])cylinder(d=3,h=12,$fn=96);}");
        args["design"] = AI::source_design_contract(prompt, {});
        auto request = repair.parse_new(args, prompt);
        CHECK_FALSE(build(request, false).ok);
        auto disconnected = arguments("cube(1); translate([4,0,0]) cube(1);");
        disconnected["design"] = AI::source_design_contract("Make a single block.", {});
        auto bad = build(repair.parse_new(disconnected, "Make a single block."), false);
        CHECK_FALSE(bad.ok);
        CHECK(AI::source_repair_needed(bad.report));
    }
    SECTION("A model-suggested section cannot veto a solid when the section is unmeasurable")
    {
        auto req = AI::parse_generate_model(arguments("cube([20,12,8]);"));
        const json probe = {{"kind", "gap"}, {"axis", "y"}, {"width_mm", 6}};
        req.design = {{"parts", json::array({{{"part", ""}, {"features", json::array({probe})}}})}};
        REQUIRE_FALSE(build(req, false).ok); // Existing and scripted contracts remain strict.
        AI::bind_design_dimensions(req, "Make a rectangular block 20 by 12 by 8 mm.");
        auto reviewed = build(req, false);
        REQUIRE(reviewed.ok);
        CHECK(reviewed.report.at("status") == "needs_review");
        CHECK(reviewed.report.at("review")[0]["issue"]["code"] == "gap_unmeasurable");
        req.design["parts"][0]["size_mm"] = {30, 12, 8};
        CHECK_FALSE(build(req, false).ok);
        req.design["parts"][0].erase("size_mm");
        req.measurement_sources["from_prompt"] = json::array({probe});
        CHECK_FALSE(build(req, false).ok);
    }
    SECTION("Explicit slot widths stay mandatory when the suggested gap station is wrong")
    {
        auto req = AI::parse_generate_model(arguments("cube([20,12,8]);"));
        const json probe = {{"kind", "gap"}, {"axis", "y"}, {"width_mm", 6}, {"center_mm", {10,6,5}}};
        req.design = {{"parts", json::array({{{"part", ""}, {"features", json::array({probe})}}})}};
        for (const char* prompt : {"Make a block with a 6 mm wide slot.", "槽宽为 6 毫米。", "Keep a gap width of 6mm."}) {
            auto bound = req;
            AI::bind_design_dimensions(bound, prompt);
            REQUIRE(bound.measurement_sources.contains("requested_gap_widths"));
            CHECK_FALSE(build(bound, false).ok);
        }
        AI::bind_design_dimensions(req, "Make a block with a 16 mm wide slot.");
        CHECK_FALSE(req.measurement_sources.contains("requested_gap_widths"));
    }
    SECTION("An open section cannot hide insufficient clearance on the pin axis")
    {
        auto req = AI::parse_generate_model(arguments("difference(){cube([20,12,8]);translate([9,-1,-1])cube([2,9,10]);}"));
        const json hole = {{"axis","z"}, {"center_mm",{10,5,4}}, {"diameter_mm",6}, {"nominal_mm",5}};
        req.design = {{"parts", json::array({{{"part", ""}, {"holes", json::array({hole})}}})}};
        AI::bind_design_dimensions(req, "Make a rectangular block with a 6 mm through opening for M5.");
        auto outcome = build(req, false);
        REQUIRE_FALSE(outcome.ok);
        auto issue = outcome.report.at("checks")[0].at("issues")[0];
        CHECK(issue.at("code") == "hole_not_enclosed");
        CHECK(issue.at("clearance_diameter_mm") == 2.);
    }
    SECTION("A local cross section cannot relax the axial length")
    {
        auto req = AI::parse_generate_model(arguments("linear_extrude(31,twist=90,slices=100) square([14,8],center=true);"));
        req.design = {{"parts", json::array({{{"part", ""}, {"size_mm", {14,8,30}}}})}};
        AI::bind_design_dimensions(req, "Twist a rectangular section 14 x 8 mm over 30 mm.");
        auto outcome = build(req, false);
        CHECK_FALSE(outcome.ok);
        REQUIRE(outcome.report.contains("review"));
        CHECK(outcome.report.at("review").size() == 2);
    }
    SECTION("A blank diameter is not a finished axis span")
    {
        auto req = AI::parse_generate_model(arguments(
            "difference(){cylinder(d=20,h=4,$fn=128);for(a=[0:90:270]) rotate(a) translate([7,-2,-1]) cube([5,4,6]);}"));
        req.design = {{"parts", json::array({{{"part", ""}, {"size_mm", {20,20,4}}}})}};
        auto explicit_size = req;
        AI::bind_design_dimensions(req, "Make a notched disk of original diameter 20 mm.");
        AI::bind_design_dimensions(explicit_size, "Make a notched disk of overall size 20 by 20 by 4 mm.");
        CHECK(build(req, false).report.at("status") == "needs_review");
        CHECK_FALSE(build(explicit_size, false).ok);
        req.code = "cube([12,16,4]);";
        CHECK_FALSE(build(req, false).ok);
    }
    SECTION("Bind and measure a centered bore independently of a translated outer cylinder")
    {
        auto req = AI::parse_generate_model(arguments("translate([2,4,0]) orca_screw_boss(10,3.4,12);"));
        AI::bind_design_dimensions(req, "A 12 mm tall spacer, OD 10 mm, with a 3.4 mm through bore.");
        const auto good = build(req, false);
        INFO(good.report.dump());
        REQUIRE(good.ok);
        CHECK(good.report.at("measurement_sources").at("from_prompt").size() == 2);
        req.code = "orca_screw_boss(10,3,12);";
        CHECK_FALSE(build(req, false).ok);
        req.code = "cylinder(d=10,h=12,$fn=96);";
        CHECK_FALSE(build(req, false).ok);
    }
    SECTION("Checks measure the actual clip seat, side thickness and open entry")
    {
        auto req = AI::parse_generate_model(arguments("orca_cable_clip(8,2,14,4);"));
        AI::bind_design_dimensions(req, "Build an open clip for an 8 mm cable, 2 mm wall, 4 mm opening and a flat back.");
        const auto good = build(req, false);
        INFO(good.report.dump());
        REQUIRE(good.ok);
        CHECK(good.report.at("checks")[0].at("features")[0].at("opening_mm").get<double>() == 4.);
        for (const auto* code : {"orca_cable_clip(8,2,14,3);", "orca_cable_clip(8,2.4,14,4);",
                                 "orca_screw_boss(12,8,14);", "orca_cable_clip(7,2,14,4);"}) {
            req.code = code;
            const auto bad = build(req, false);
            INFO(code);
            INFO(bad.report.dump());
            CHECK_FALSE(bad.ok);
        }
    }
    SECTION("A checked step module cannot silently omit the middle step")
    {
        auto req = AI::parse_generate_model(arguments("orca_step_block([[10,6],[12,9],[18,15]],18);"));
        AI::bind_design_dimensions(req, "Make steps with lengths 10,12,18 mm and heights 6,9,15 mm.");
        const auto good = build(req, false);
        INFO(good.report.dump());
        REQUIRE(good.ok);
        REQUIRE(good.report.at("checks")[0].at("features")[0].at("kind") == "steps");
        req.code = "orca_step_block([[22,6],[18,15]],18);";
        const auto bad = build(req, false);
        CHECK_FALSE(bad.ok);
    }
    SECTION("The library and the independent profile agree for a drilled flanged part")
    {
        auto req = AI::parse_generate_model(arguments("orca_stepped_shaft([[32,5],[18,21]],8);"));
        AI::bind_design_dimensions(req, "Flanged bushing. Flange OD 32 mm, thickness 5 mm, barrel OD 18 mm, total length 26 mm.");
        const auto good = build(req, false);
        INFO(good.report.dump());
        REQUIRE(good.ok);
        CHECK(good.report.at("checks")[0].at("features")[0].at("kind") == "shaft");
        req.code = "orca_stepped_shaft([[32,6],[18,20]],8);";
        CHECK_FALSE(build(req, false).ok);
    }
    SECTION("Full-height taper cannot pass as a cylindrical spacer")
    {
        auto request = AI::parse_generate_model(arguments("cylinder(d1=9.2,d2=10,h=12);"));
        AI::bind_design_dimensions(request, "Make a cylindrical spacer, OD 10 mm.");
        const auto bad = build(request, false);
        INFO(bad.report.dump());
        CHECK_FALSE(bad.ok);
        CHECK(bad.report.at("checks").at(0).at("features").at(0).at("status") == "cylinder_diameter");
        request.code = "cylinder(d=10,h=12,$fn=64);";
        CHECK(build(request, false).ok);
    }
    SECTION("A round blind cut uses sufficient facets and an explicit octagon fails")
    {
        const std::string prompt = "Cut a centered 4.6 mm blind pocket 7 mm deep from the top.";
        auto request = AI::parse_generate_model(arguments("difference(){cube([20,16,12]); translate([10,8,5]) cylinder(d=4.6,h=8);}"));
        AI::bind_design_dimensions(request, prompt);
        const auto good = build(request, false);
        INFO(good.report.dump());
        CHECK(good.ok);
        request.code = "$fn=8;" + request.code;
        const auto bad = build(request, false);
        CHECK_FALSE(bad.ok);
        CHECK(bad.report.at("checks").at(0).at("features").at(0).at("status") == "pocket_diameter");
    }
    SECTION("A teardrop keeps the straight screw passage without repeating the round roof advice")
    {
        AI::GenerateModelRequest request;
        request.name = "Mount";
        request.design = {{"parts", json::array({{{"part", ""}, {"size_mm", {20, 8, 20}},
                          {"holes", json::array({{{"axis", "y"}, {"center_mm", {10, 4, 10}},
                                                {"diameter_mm", 4.5}, {"nominal_mm", 4}}})}}})}};
        request.code = "difference(){cube([20,8,20]);translate([10,4,10]) orca_teardrop_hole(4.5,14);}";
        const auto result = build(request, false);
        INFO(result.report.dump());
        REQUIRE(result.ok);
        const auto& check = result.report.at("checks").at(0);
        CHECK(check.at("holes").at(0).at("status") == "passed");
        CHECK_FALSE(check.at("print_features").at("counts").contains("horizontal_hole"));
    }
    SECTION("Retained scale affects printable size while the program target is unchanged")
    {
        auto request = AI::parse_generate_model(design_candidates("cube([20,12,6]);"));
        request.code = std::move(request.alternative_code);
        request.alternative_code.clear();
        AI::DesignBuild::Placements placements;
        placements[""].config = DynamicPrintConfig::full_print_config();
        placements[""].linear.linear()(0, 0) = 2.;
        AI::DesignBuild worker(request, DynamicPrintConfig::full_print_config(), Vec3d(35, 40, 50),
                               OPENSCAD_TEST_EXECUTABLE, false, std::move(placements));
        const auto result = worker.take();
        REQUIRE_FALSE(result.ok);
        const auto& check = result.report.at("checks").at(0);
        CHECK(check.at("size_mm").at(0) == 20);
        CHECK(check.at("print_size_mm").at(0) == 40);
        CHECK(check.contains("exceeds_build_volume_mm"));
    }
    SECTION("Only the alternative passes the shared dimensional checks")
    {
        const auto request = AI::parse_generate_model(design_candidates("cube([20,12,6]);"));
        const auto result  = build(request, true);
        INFO(result.report.dump());
        REQUIRE(result.ok);
        CHECK(result.report["status"] == "checked");
        CHECK(result.report["comparison"]["primary"]["passed"] == false);
        CHECK(result.report["comparison"]["alternative"]["passed"] == true);
        CHECK(result.report["comparison"]["selected"] == "alternative");
        CHECK(result.code == request.alternative_code);
        REQUIRE(result.built.size() == 1);
        REQUIRE(result.outcomes.size() == 1);
        CHECK_THAT(result.built.front().mesh.bounding_box().size().x(), WithinAbs(20., 0.001));
        CHECK(result.outcomes.front().view_png_base64.empty());
        // Bare base64 PNG signature and IHDR with width and height both equal to 768.
        CHECK(result.view.rfind("iVBORw0KGgoAAAANSUhEUgAAAwAAAAMA", 0) == 0);
    }
    SECTION("Neither draft passes and a targeted repair fixes the original")
    {
        const auto request = AI::parse_generate_model(design_candidates("cube([18,12,6]);"));
        auto       result  = build(request, true);
        INFO(result.report.dump());
        REQUIRE_FALSE(result.ok);
        CHECK(result.report["status"] == "needs_repair");
        CHECK(result.report["comparison"]["selected"] == "none");
        CHECK(result.report["comparison"]["primary"]["passed"] == false);
        CHECK(result.report["comparison"]["alternative"]["passed"] == false);
        CHECK(result.view.empty());
        AI::DesignRepair repair;
        repair.failed(request, result.report);
        CHECK(result.report["imported"] == false);
        REQUIRE(repair.pending());
        const auto fixed = repair.retry(repair_edits("19", "20"));
        CHECK(fixed.design == request.design);
        CHECK(fixed.alternative_code.empty());
        const auto rebuilt = build(fixed, false);
        INFO(rebuilt.report.dump());
        REQUIRE(rebuilt.ok);
        CHECK_FALSE(rebuilt.report.contains("comparison"));
        CHECK(rebuilt.view.empty());
        CHECK(rebuilt.code == "cube([20,12,6]);");
    }
    SECTION("A cosmetic edit after comparison cannot buy another attempt at the same failure")
    {
        const auto request = AI::parse_generate_model(design_candidates("cube([18,12,6]);"));
        auto       failed  = build(request, false);
        REQUIRE_FALSE(failed.ok);
        REQUIRE(failed.report.contains("comparison"));
        AI::DesignRepair repair;
        repair.failed(request, failed.report);
        const auto same_shape = repair.retry(repair_edits("19", "19.0"));
        auto       repeated   = build(same_shape, false);
        INFO(repeated.report.dump());
        REQUIRE_FALSE(repeated.ok);
        CHECK_FALSE(repeated.report.contains("comparison"));
        repair.failed(same_shape, repeated.report);
        CHECK(repeated.report["remaining_repairs"] == 0);
        CHECK(repair.exhausted());
        CHECK_FALSE(repair.pending());
    }
#endif
}

TEST_CASE("Assistant edit_model_code replaces named pieces of the code", "[AIPrintAssistant][fast]")
{
    using Edits            = std::vector<AI::CodeEdit>;
    const std::string code = "width = 20;\nheight = 10;\ncube([width, width, height]);\n";
    CHECK(AI::apply_code_edits(code, Edits{{"height = 10;", "height = 12;"}}) ==
          "width = 20;\nheight = 12;\ncube([width, width, height]);\n");
    // Edits are made in order: the second is looked for in what the first left.
    CHECK(AI::apply_code_edits(code, Edits{{"width = 20;", "w = 20;"}, {"[width, width, height]", "[w, w, height]"}}) ==
          "w = 20;\nheight = 10;\ncube([w, w, height]);\n");
    CHECK(AI::apply_code_edits(code, Edits{{"height = 10;\n", ""}}) == "width = 20;\ncube([width, width, height]);\n");
    // Line ends are compared as LF, whichever the code or the edit was written with.
    CHECK(AI::apply_code_edits("a = 1;\r\nb = 2;\r\n", Edits{{"a = 1;\nb = 2;", "a = 3;"}}) == "a = 3;\n");
    CHECK(AI::apply_code_edits("a = 1;\nb = 2;\n", Edits{{"a = 1;\r\nb = 2;", "a = 3;"}}) == "a = 3;\n");
    // An edit that cannot be placed changes nothing and is named.
    CHECK_THROWS_WITH(AI::apply_code_edits(code, Edits{{"height = 10;", "height = 12;"}, {"depth", "d"}}),
                      Catch::Matchers::StartsWith("Edit 2: its old text is not in the code. Nothing was changed."));
    CHECK_THROWS_WITH(AI::apply_code_edits(code, Edits{{"width", "w"}}),
                      Catch::Matchers::StartsWith("Edit 1: its old text occurs 3 times in the code. Nothing was changed."));
    CHECK_THROWS(AI::apply_code_edits(code, Edits{{"", "x"}}));
    CHECK_THROWS(AI::apply_code_edits(code, Edits{{"height", "height"}}));

    const json one     = {{"old", "a"}, {"new", "b"}};
    const auto request = AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}});
    CHECK(request.object_id == "42");
    CHECK(request.name.empty());
    REQUIRE(request.edits.size() == 1);
    CHECK(request.edits[0].old_text == "a");
    CHECK(request.edits[0].new_text == "b");
    // The name is tidied like generate_model's, and an array sent as its own text means the same.
    const auto named = AI::parse_edit_model_code({{"object_id", "42"}, {"name", " New\tname "}, {"edits", "[{\"old\":\"a\",\"new\":\"\"}]"}});
    CHECK(named.name == "New name");
    REQUIRE(named.edits.size() == 1);
    CHECK(named.edits[0].new_text.empty());
    CHECK(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}, {"name", nullptr}}).name.empty());
    CHECK(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json(AI::MAX_CODE_EDITS, one)}}).edits.size() == AI::MAX_CODE_EDITS);
    CHECK_THROWS(AI::parse_edit_model_code({{"edits", json::array({one})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", ""}, {"edits", json::array({one})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "4a"}, {"edits", json::array({one})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array()}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json(AI::MAX_CODE_EDITS + 1, one)}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({json({{"old", "a"}})})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({json({{"old", "a"}, {"new", 1}})})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({json({{"old", "a"}, {"new", "b"}, {"all", true}})})}}));
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}, {"code", "cube(1);"}}));
    CHECK_THROWS(AI::parse_edit_model_code(json::array()));
}

TEST_CASE("Assistant OpenSCAD messages hide the temporary folder", "[AIPrintAssistant][fast]")
{
    const std::string folder = "C:\\Users\\me\\AppData\\Local\\Temp\\snapmaker-orca-openscad\\ab12";
    const std::string log    = "Fontconfig error: Cannot load default config file: File not found\r\n"
                               "ERROR: Parser error: syntax error in file model.scad, line 3\r\n"
                               "Can't parse file 'C:/Users/me/AppData/Local/Temp/snapmaker-orca-openscad/ab12/model.scad'!\r\n"
                               "\r\n"
                               "WARNING: Ignoring unknown module 'foo' in file C:\\Users\\me\\AppData\\Local\\Temp\\snapmaker-orca-openscad\\ab12\\"
                               "model.scad, line 1\r\n"
                               "ECHO: \"w=\", 12\r\n";
    CHECK(AI::openscad_messages(log, folder) == "ERROR: Parser error: syntax error in file model.scad, line 3\n"
                                                "Can't parse file 'model.scad'!\n"
                                                "WARNING: Ignoring unknown module 'foo' in file model.scad, line 1\n"
                                                "ECHO: \"w=\", 12\n");
    std::string trace;
    for (int i = 0; i < 200; ++i)
        trace += "TRACE: called by 'r' in file model.scad, line 1\n";
    const auto capped = AI::openscad_messages(trace, folder);
    CHECK(capped.find("... 140 more lines") != std::string::npos);
    CHECK(capped.size() < 6100);
    CHECK(AI::openscad_messages("Fontconfig error: x\n\n", folder).empty());
    // A note about OpenSCAD's own installation came with every result and says nothing about the code.
    CHECK(AI::openscad_messages("Could not initialize localization (application path is 'D:/app/openscad').\nECHO: 1\n", folder) == "ECHO: 1\n");
}

TEST_CASE("Assistant generated models land on the plate and rebuild in place", "[AIPrintAssistant][fast]")
{
    Model                    model;
    const Vec3d              plate(120., 110., 0.);
    AI::GenerateModelRequest request{"Block", "cube([20, 10, 5]);", ""};
    // OpenSCAD's own origin does not matter.
    TriangleMesh mesh = make_cube(20, 10, 5);
    mesh.translate(100.f, -40.f, 7.f);
    auto edit = AI::prepare_generated_model(model, mesh, request, "", plate);
    CHECK(model.objects.empty());
    CHECK(edit.model_changed);
    REQUIRE(edit.model.objects.size() == 1);
    auto* object = edit.model.objects.front();
    REQUIRE(object->volumes.size() == 1);
    CHECK(object->name == "Block");
    CHECK(object->volumes.front()->name == "Block");
    CHECK(edit.result["object_id"] == std::to_string(object->id().id));
    CHECK(edit.result["volume_id"] == std::to_string(object->volumes.front()->id().id));
    auto box = object->instance_bounding_box(0);
    CHECK_THAT(box.center().x(), WithinAbs(120., 1e-4));
    CHECK_THAT(box.center().y(), WithinAbs(110., 1e-4));
    CHECK_THAT(box.min.z(), WithinAbs(0., 1e-4));
    CHECK_THAT(box.size().x(), WithinAbs(20., 1e-4));
    CHECK_THAT(box.size().z(), WithinAbs(5., 1e-4));
    CHECK_THROWS(AI::prepare_generated_model(model, mesh, request, "", std::nullopt));
    CHECK_THROWS(AI::prepare_generated_model(model, TriangleMesh(), request, "", plate));
    CHECK_THROWS(AI::prepare_generated_model(model, make_cube(2500, 10, 10), request, "", plate));

    // Rebuilding keeps placement, filament and the object's other parts.
    model           = edit.model;
    auto* generated = model.objects.front();
    auto* part      = generated->volumes.front();
    generated->instances.front()->set_offset(Vec3d(50., 60., 0.));
    generated->instances.front()->set_rotation(Vec3d(0., 0., PI / 2.));
    part->config.set("extruder", 2);
    TriangleSelector selector(part->mesh());
    selector.set_facet(0, EnforcerBlockerType::Extruder3);
    part->mmu_segmentation_facets.set(selector);
    REQUIRE(part->is_mm_painted());
    generated->add_volume(make_cube(2, 2, 2), ModelVolumeType::MODEL_PART, false)->name = "Label";
    const auto old_id = part->id();
    request.object_id = std::to_string(generated->id().id);
    auto rebuilt      = AI::prepare_generated_model(model, make_cube(30, 30, 30), request, std::to_string(old_id.id), std::nullopt);
    REQUIRE(rebuilt.model.objects.size() == 1);
    const auto* object2 = rebuilt.model.objects.front();
    REQUIRE(object2->volumes.size() == 2);
    const ModelVolume* replaced = nullptr;
    for (const auto* volume : object2->volumes)
        if (volume->name == "Block")
            replaced = volume;
    REQUIRE(replaced);
    CHECK(replaced->id() != old_id);
    CHECK(rebuilt.result["volume_id"] == std::to_string(replaced->id().id));
    CHECK(replaced->extruder_id() == 2);
    CHECK_FALSE(replaced->is_mm_painted());
    CHECK_THAT(replaced->mesh().bounding_box().size().x(), WithinAbs(30., 1e-4));
    CHECK_THAT(object2->instances.front()->get_offset().x(), WithinAbs(50., 1e-4));
    CHECK_THAT(object2->instances.front()->get_rotation().z(), WithinAbs(PI / 2., 1e-6));
    CHECK_THAT(object2->instance_bounding_box(0).min.z(), WithinAbs(0., 1e-4));
    CHECK(part->is_mm_painted());
    CHECK_THROWS(AI::prepare_generated_model(model, make_cube(3, 3, 3), request, "123456789", std::nullopt));
    request.object_id = "123456789";
    CHECK_THROWS(AI::prepare_generated_model(model, make_cube(3, 3, 3), request, std::to_string(old_id.id), std::nullopt));
}

TEST_CASE("Assistant remembers generated code only for the matching mesh", "[AIPrintAssistant][fast]")
{
    Model model;
    auto* object = model.add_object();
    auto* volume = object->add_volume(make_cube(10, 10, 10));
    object->add_instance();
    AI::GeneratedModels sources;
    CHECK(sources.find(*volume) == nullptr);
    sources.record(*volume, "Cube", "cube(10);");
    REQUIRE(sources.find(*volume) != nullptr);
    CHECK(sources.find(*volume)->name == "Cube");
    CHECK(sources.find(*volume)->code == "cube(10);");
    // Copies of the model, as in undo and preview checkpoints, keep IDs and meshes.
    const Model copy = model;
    REQUIRE(sources.find(*copy.objects.front()->volumes.front()) != nullptr);
    // After a mesh edit the code no longer describes the part.
    auto scaled = volume->mesh();
    scaled.scale(2.f);
    volume->set_mesh(std::move(scaled));
    CHECK(sources.find(*volume) == nullptr);
    // Each version is found for its own mesh.
    sources.record(*volume, "Cube", "scale(2) cube(10);");
    CHECK(sources.find(*volume)->code == "scale(2) cube(10);");
    CHECK(sources.find(*copy.objects.front()->volumes.front())->code == "cube(10);");
    // Another part with the same mesh has no code.
    auto* other = object->add_volume(make_cube(10, 10, 10));
    CHECK(sources.find(*other) == nullptr);
}

TEST_CASE("Assistant generate_model tools and rendered views reach the provider", "[AIPrintAssistant][fast]")
{
    for (const auto provider : AI::PROVIDERS) {
        DYNAMIC_SECTION("Provider " << AI::provider_id(provider))
        {
            const auto request = json::parse(AI::make_chat_request(provider, AI::provider_info(provider).default_model,
                                                                   json::array({AI::chat_user_message(provider, "Hello")})));
            json generate, source, edit;
            for (const auto& tool : request["tools"]) {
                const auto& definition = AI::uses_chat_completions(provider) ? tool["function"] : tool;
                const auto  schema     = AI::uses_chat_completions(provider) ? definition["parameters"] : definition["input_schema"];
                if (definition["name"] == "generate_model")
                    generate = schema;
                if (definition["name"] == "edit_model_code")
                    edit = schema;
                if (definition["name"] == "get_model_source")
                    source = schema;
            }
            CHECK(generate == AI::generate_model_schema());
            CHECK(generate["required"] == json({"name", "code", "object_id"}));
            CHECK(source["required"] == json({"object_id"}));
            const auto system = AI::uses_chat_completions(provider) ? request["messages"][0]["content"].get<std::string>() :
                                                                      request["system"][0]["text"].get<std::string>();
            CHECK(system.find("call generate_model") != std::string::npos);
            CHECK(system.find("get_model_source") != std::string::npos);
            // A change to a generated model sends the pieces that differ, not the program again.
            CHECK(edit == AI::edit_model_code_schema());
            CHECK(edit["required"] == json({"object_id", "edits"}));
            CHECK(system.find("To change a generated model, call edit_model_code") != std::string::npos);
            CHECK(system.find("Do not send the whole code again for a change") != std::string::npos);
            // Generated models are designed for printing, in parts where one solid would not print well.
            CHECK(generate["properties"].contains("parts"));
            CHECK(edit["properties"].contains("parts"));
            CHECK(system.find("Z = 0 is the plate") != std::string::npos);
            CHECK(system.find("declare part = \"all\"; at the top of the program") != std::string::npos);
            CHECK(system.find("Read print_check in the result") != std::string::npos);
            CHECK(system.find("walls at least 1.2 mm") == std::string::npos);

            AI::ChatToolCall call;
            call.id                                 = "call_1";
            call.name                               = "generate_model";
            const std::vector<AI::ImageInput> views = {{"image/png", "YWJj", 512, 512}};
            const auto message = AI::chat_tool_result(provider, call, {{"status", "imported"}}, false, views);
            const auto plain   = AI::chat_tool_result(provider, call, {{"status", "imported"}}, false);
            if (AI::uses_chat_completions(provider)) {
                // Chat-completions tool messages carry text only.
                CHECK(message == plain);
                CHECK(message.dump().find("YWJj") == std::string::npos);
            } else {
                const auto& content = message["content"][0]["content"];
                REQUIRE(content.is_array());
                REQUIRE(content.size() == 2);
                CHECK(json::parse(content[0]["text"].get<std::string>())["status"] == "imported");
                CHECK(content[1]["type"] == "image");
                CHECK(content[1]["source"]["data"] == "YWJj");
                CHECK(plain["content"][0]["content"].is_string());
                CHECK_THROWS(AI::chat_tool_result(provider, call, {}, false, {{"image/gif", "YWJj", 1, 1}}));
            }
        }
    }
}

TEST_CASE("Assistant designs in parts are one program built part by part", "[AIPrintAssistant][fast]")
{
    const std::string code = "// part = \"none\";\n"
                             "part = \"all\"; // which to draw\n"
                             "module lid(part = \"x\") { cube([20, 20, 2]); }\n"
                             "if (part == \"lid\" || part == \"all\") lid();\n"
                             "if (part == \"box\" || part == \"all\") cube(20);\n";
    const json  with_parts = {{"name", "Box"}, {"code", code}, {"object_id", ""}, {"parts", {"box", "lid"}}};
    CHECK(AI::parse_generate_model(with_parts).parts == std::vector<std::string>{"box", "lid"});
    CHECK(AI::generate_model_schema()["properties"].contains("parts"));
    // The program for one part differs only in what its top-level part holds.
    const auto lid = AI::part_program(code, "lid");
    CHECK(lid.find("// part = \"none\";\npart = \"lid\"; // which to draw\n") == 0);
    CHECK(lid.find("module lid(part = \"x\")") != std::string::npos);
    CHECK(lid.find("part == \"all\"") != std::string::npos);
    CHECK(AI::part_program(code, "box").find("\npart = \"box\";") != std::string::npos);
    CHECK(AI::part_program("part=\"\";cube(1);", "a") == "part=\"a\";cube(1);");
    const std::string selector = "part /* selector */ = // one part for export\r\n /* default */ ";
    CHECK(AI::part_program(selector + "\"all\";cube(1);", "lid") == selector + "\"lid\";cube(1);");
    CHECK_THROWS(AI::part_program("part // = \"all\";", "lid"));
    CHECK_THROWS(AI::part_program("part = /* \"all\"; cube(1);", "lid"));
    CHECK_THROWS(AI::part_program("if (part /* selector */ == \"all\") cube(1);", "lid"));
    // Without the assignment at its top level the program cannot be told which part to draw.
    CHECK_THROWS(AI::part_program("cube(1);", "lid"));
    CHECK_THROWS(AI::part_program("module m() { part = \"all\"; cube(1); }\nm();", "lid"));
    CHECK_THROWS(AI::part_program("/* part = \"all\"; */ echo(\"part = \\\"all\\\";\"); cube(1);", "lid"));
    CHECK_THROWS(AI::part_program("if (part == \"all\") cube(1);", "lid"));
    CHECK_THROWS(AI::parse_generate_model({{"name", "Box"}, {"code", "cube(1);"}, {"object_id", ""}, {"parts", {"box"}}}));
    // Names are plain, each once, and at most eight.
    auto named = [&](json names) {
        json arguments     = with_parts;
        arguments["parts"] = std::move(names);
        return AI::parse_generate_model(arguments).parts;
    };
    CHECK(named(json::array()).empty());
    CHECK(named(nullptr).empty());
    CHECK(named("[\"box\",\"lid\"]").size() == 2);
    CHECK(named(json::array({"a", "b_2", "c3", "d", "e", "f", "g", "h"})).size() == AI::MAX_MODEL_PARTS);
    CHECK_THROWS(named(json::array({"a", "b", "c", "d", "e", "f", "g", "h", "i"})));
    CHECK_THROWS(named(json::array({"Lid"})));
    CHECK_THROWS(named(json::array({"a b"})));
    CHECK_THROWS(named(json::array({"all"})));
    CHECK_THROWS(named(json::array({""})));
    CHECK_THROWS(named(json::array({"lid", "lid"})));
    CHECK_THROWS(named(json::array({5})));
    CHECK_THROWS(named(std::string(40, 'a')));
    // An edit names the parts only when they change.
    const json one = {{"old", "cube(20)"}, {"new", "cube(30)"}};
    CHECK_FALSE(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}}).parts.has_value());
    const auto edit = AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}, {"parts", {"box", "lid", "hinge"}}});
    REQUIRE(edit.parts.has_value());
    CHECK(edit.parts->size() == 3);
    CHECK_THROWS(AI::parse_edit_model_code({{"object_id", "42"}, {"edits", json::array({one})}, {"parts", {"Box"}}}));
}

TEST_CASE("Assistant lays a generated part the way it prints most easily", "[AIPrintAssistant][fast]")
{
    // A block lies on its largest face already.
    const auto block = make_cube(40, 20, 10);
    auto       way   = AI::best_orientation(block.its, 30.);
    CHECK_FALSE(way.turned);
    CHECK(way.written.flat);
    CHECK_FALSE(way.written.supports);
    CHECK_THAT(way.written.flat_area, WithinAbs(800., 1e-3));
    CHECK_THAT(way.written.height, WithinAbs(10., 1e-4));
    // On its end it stands, with less on the plate: nothing is wrong with it, so it stays.
    CHECK_THAT(AI::print_stance(block.its, Eigen::AngleAxisd(PI / 2., Vec3d::UnitY()).toRotationMatrix(), 30.).flat_area, WithinAbs(200., 1e-3));

    // A T drawn standing on its stem holds its bar in the air. Lying down it needs nothing.
    TriangleMesh t = make_cube(10, 10, 20);
    t.translate(15.f, 0.f, 0.f);
    TriangleMesh bar = make_cube(40, 10, 5);
    bar.translate(0.f, 0.f, 20.f);
    t.merge(bar);
    for (const bool automatic : {false, true}) {
        way = AI::best_orientation(t.its, 30., automatic);
        CHECK(way.written.flat);
        CHECK(way.written.supports);
        REQUIRE(way.turned);
        CHECK(way.reason == "needs_supports");
        CHECK(way.chosen.flat);
        CHECK_FALSE(way.chosen.supports);
        CHECK(way.chosen.flat_area >= 400. - 1e-3);
        // A turn, never a mirror image.
        CHECK_THAT(way.rotation.determinant(), WithinAbs(1., 1e-6));
        CHECK((way.rotation * way.rotation.transpose() - Matrix3d::Identity()).norm() < 1e-6);
    }

    // A wedge drawn on its sloping face has nothing flat on the plate.
    TriangleMesh tipped = make_cube(30, 20, 10);
    tipped.transform(Transform3d(Eigen::AngleAxisd(25. * PI / 180., Vec3d::UnitY())));
    way = AI::best_orientation(tipped.its, 30., false);
    CHECK_FALSE(way.written.flat);
    // No axis direction is flat either, so the slicer's own auto-orient is what finds the face.
    way = AI::best_orientation(tipped.its, 30.);
    REQUIRE(way.turned);
    CHECK(way.reason == "no_flat_face");
    CHECK(way.chosen.flat);
    CHECK_FALSE(way.chosen.supports);
    CHECK_THAT(way.rotation.determinant(), WithinAbs(1., 1e-6));

    // A ball has no flat face whichever way it is turned, so it stays as it was drawn.
    way = AI::best_orientation(its_make_sphere(10., PI / 18.), 30.);
    CHECK_FALSE(way.turned);
    CHECK_FALSE(way.written.flat);

    // A plate drawn standing on its thin edge comes loose while it prints; it is laid flat.
    way = AI::best_orientation(make_cube(40, 2, 30).its, 30., false);
    CHECK(way.written.slender);
    REQUIRE(way.turned);
    CHECK(way.reason == "tall_and_narrow");
    CHECK_THAT(way.chosen.flat_area, WithinAbs(1200., 1e-3));
    CHECK_THAT(way.chosen.height, WithinAbs(2., 1e-4));
    // A cup is tall and stays: lying on its side it would have no flat face.
    CHECK_FALSE(AI::best_orientation(its_make_cylinder(10., 90.), 30., false).turned);
}

TEST_CASE("Assistant finds free places on the plate for new parts", "[AIPrintAssistant][fast]")
{
    const BoundingBoxf plate(Vec2d(0., 0.), Vec2d(200., 200.));
    auto               box = [](const Vec2d& centre, const Vec2d& size) { return BoundingBoxf(centre - size / 2., centre + size / 2.); };
    // An empty plate: the centre.
    auto places = AI::free_places(plate, {}, {Vec2d(20., 20.)});
    REQUIRE(places.size() == 1);
    CHECK(places.front().clear);
    CHECK((places.front().centre - Vec2d(100., 100.)).norm() < 1e-9);
    // Something at the centre: beside it, with a gap.
    const auto middle = box(Vec2d(100., 100.), Vec2d(40., 40.));
    places            = AI::free_places(plate, {middle}, {Vec2d(20., 20.), Vec2d(30., 10.)});
    REQUIRE(places.size() == 2);
    const auto first = box(places[0].centre, Vec2d(20., 20.)), second = box(places[1].centre, Vec2d(30., 10.));
    CHECK(places[0].clear);
    CHECK(places[1].clear);
    CHECK_FALSE(first.overlap(middle));
    CHECK_FALSE(second.overlap(middle));
    CHECK_FALSE(first.overlap(second));
    CHECK_THAT((places[0].centre - Vec2d(100., 100.)).norm(), WithinAbs(40., 1e-9));
    for (const auto& placed : {first, second}) {
        CHECK(placed.min.x() >= 0.);
        CHECK(placed.min.y() >= 0.);
        CHECK(placed.max.x() <= 200.);
        CHECK(placed.max.y() <= 200.);
    }
    // The same every time.
    CHECK((AI::free_places(plate, {middle}, {Vec2d(20., 20.)}).front().centre - places[0].centre).norm() < 1e-9);
    // Larger than the plate, or no room left: the centre, and it says so.
    CHECK_FALSE(AI::free_places(plate, {}, {Vec2d(300., 20.)}).front().clear);
    places = AI::free_places(plate, {box(Vec2d(100., 100.), Vec2d(200., 200.))}, {Vec2d(20., 20.)});
    CHECK_FALSE(places.front().clear);
    CHECK((places.front().centre - Vec2d(100., 100.)).norm() < 1e-9);
}

TEST_CASE("Assistant imports and rebuilds a design in parts in one step", "[AIPrintAssistant][fast]")
{
    Model         model;
    AI::PlateRoom room;
    room.plate = BoundingBoxf(Vec2d(0., 0.), Vec2d(200., 200.));
    AI::GenerateModelRequest request{"Case", "part = \"all\";", "", {"box", "lid"}};
    auto part = [](const std::string& name, TriangleMesh mesh) { return AI::GeneratedPart{name, std::move(mesh)}; };
    auto edit = AI::prepare_generated_parts(model, {part("box", make_cube(40, 30, 20)), part("lid", make_cube(40, 30, 2))}, request, {}, room, 30.);
    REQUIRE(edit.model.objects.size() == 2);
    REQUIRE(edit.result["parts"].size() == 2);
    CHECK(edit.model.objects[0]->name == "Case - box");
    CHECK(edit.model.objects[1]->name == "Case - lid");
    for (size_t i = 0; i < 2; ++i) {
        const auto& item = edit.result["parts"][i];
        CHECK(item["part"] == request.parts[i]);
        CHECK(item["status"] == "added");
        CHECK(item["object_id"] == std::to_string(edit.model.objects[i]->id().id));
        CHECK(item["volume_id"] == std::to_string(edit.model.objects[i]->volumes.front()->id().id));
        CHECK_FALSE(item.contains("turned"));
        CHECK_FALSE(item.contains("placed"));
        CHECK(item["flat_on_plate_mm2"] == 1200.);
        CHECK_THAT(edit.model.objects[i]->instance_bounding_box(0).min.z(), WithinAbs(0., 1e-4));
    }
    CHECK(edit.result["object_id"] == edit.result["parts"][0]["object_id"]);
    // Each has a place of its own on the plate.
    auto footprint = [](const ModelObject& object) {
        const auto box = object.instance_bounding_box(0);
        return BoundingBoxf(Vec2d(box.min.x(), box.min.y()), Vec2d(box.max.x(), box.max.y()));
    };
    CHECK_FALSE(footprint(*edit.model.objects[0]).overlap(footprint(*edit.model.objects[1])));
    CHECK((footprint(*edit.model.objects[0]).center() - Vec2d(100., 100.)).norm() < 1e-4);
    // What stands on the plate already is kept clear of.
    room.taken.push_back(BoundingBoxf(Vec2d(60., 60.), Vec2d(140., 140.)));
    const auto beside = AI::prepare_generated_parts(model, {part("box", make_cube(40, 30, 20))}, request, {}, room, 30.);
    CHECK_FALSE(footprint(*beside.model.objects[0]).overlap(room.taken.front()));
    room.taken.clear();

    // A rebuild: the box comes out the same and is left alone, painting and all; the lid is replaced.
    model     = edit.model;
    auto* box = model.objects[0]->volumes.front();
    auto* lid = model.objects[1]->volumes.front();
    TriangleSelector selector(box->mesh());
    selector.set_facet(0, EnforcerBlockerType::Extruder3);
    box->mmu_segmentation_facets.set(selector);
    model.objects[1]->instances.front()->set_offset(Vec3d(30., 40., 0.));
    const std::vector<AI::PlacedPart> existing{{"box", std::to_string(model.objects[0]->id().id), std::to_string(box->id().id)},
                                               {"lid", std::to_string(model.objects[1]->id().id), std::to_string(lid->id().id)}};
    const auto box_id = box->id(), lid_id = lid->id();
    request.object_id = existing[1].object_id;
    auto rebuilt      = AI::prepare_generated_parts(model, {part("box", make_cube(40, 30, 20)), part("lid", make_cube(40, 30, 3))}, request, existing,
                                                    room, 30.);
    REQUIRE(rebuilt.model.objects.size() == 2);
    CHECK(rebuilt.result["parts"][0]["status"] == "unchanged");
    CHECK(rebuilt.result["parts"][1]["status"] == "rebuilt");
    CHECK(rebuilt.model.objects[0]->volumes.front()->id() == box_id);
    CHECK(rebuilt.model.objects[0]->volumes.front()->is_mm_painted());
    CHECK(rebuilt.model.objects[1]->volumes.front()->id() != lid_id);
    CHECK(rebuilt.result["parts"][1]["volume_id"] == std::to_string(rebuilt.model.objects[1]->volumes.front()->id().id));
    CHECK_THAT(rebuilt.model.objects[1]->instance_bounding_box(0).size().z(), WithinAbs(3., 1e-4));
    CHECK_THAT(rebuilt.model.objects[1]->instances.front()->get_offset().x(), WithinAbs(30., 1e-6));
    // The hull is that of the mesh the volume has now, for a part that was added and for one that was rebuilt.
    CHECK_THAT(edit.model.objects[1]->volumes.front()->get_convex_hull().bounding_box().size().z(), WithinAbs(2., 1e-4));
    CHECK_THAT(rebuilt.model.objects[1]->volumes.front()->get_convex_hull().bounding_box().size().z(), WithinAbs(3., 1e-4));

    // A part the design no longer has leaves with it, and a new one gets a free place.
    request.parts = {"box", "clip"};
    auto changed  = AI::prepare_generated_parts(model, {part("box", make_cube(40, 30, 20)), part("clip", make_cube(10, 10, 4))}, request, existing,
                                               room, 30.);
    REQUIRE(changed.model.objects.size() == 2);
    CHECK(changed.model.objects[0]->id() == model.objects[0]->id());
    CHECK(changed.model.objects[1]->name == "Case - clip");
    REQUIRE(changed.result["parts"].size() == 3);
    CHECK(changed.result["parts"][1]["status"] == "added");
    CHECK(changed.result["parts"][2] == json({{"part", "lid"}, {"object_id", existing[1].object_id}, {"status", "removed"}}));

    // A part that draws nothing fails the whole design, by name.
    CHECK_THROWS_WITH(AI::prepare_generated_parts(model, {part("box", make_cube(40, 30, 20)), part("clip", TriangleMesh())}, request, existing, room, 30.),
                      Catch::Matchers::ContainsSubstring("part clip"));
    CHECK_THROWS(AI::prepare_generated_parts(Model(), {part("box", make_cube(4, 4, 4))}, request, {}, std::nullopt, 30.));
    CHECK_THROWS(AI::prepare_generated_parts(Model(), {}, request, {}, room, 30.));

    // A part drawn the wrong way up is laid down, and the result says which way of the program is up now.
    TriangleMesh hook = make_cube(40, 2, 30);
    const auto   laid = AI::prepare_generated_parts(Model(), {part("hook", hook)}, request, {}, room, 30.);
    const auto&  item = laid.result["parts"][0];
    REQUIRE(item.contains("turned"));
    CHECK(item["turned"]["reason"] == "tall_and_narrow");
    CHECK(std::abs(item["turned"]["program_up"][1].get<double>()) == 1.);
    CHECK(item["size_mm"] == json({40., 30., 2.}));
    CHECK_THAT(laid.model.objects.front()->instance_bounding_box(0).size().z(), WithinAbs(2., 1e-4));
    // A version that is put back is neither turned nor moved.
    AI::GeneratedPart back{"hook", hook, true};
    const auto        kept = AI::prepare_generated_parts(Model(), {back}, request, {}, room, 30.);
    CHECK_FALSE(kept.result["parts"][0].contains("turned"));
    CHECK(kept.model.objects.front()->volumes.front()->mesh().its.vertices == hook.its.vertices);
}

TEST_CASE("Assistant places additions against the rebuilt plate", "[AIPrintAssistant][fast]")
{
    AI::PlateRoom room;
    room.plate = BoundingBoxf(Vec2d(0., 0.), Vec2d(200., 200.));
    AI::GenerateModelRequest request{"Case", "part = \"all\";", "", {"base"}};
    auto original = AI::prepare_generated_parts(Model(), {{"base", make_cube(10, 10, 2)}}, request, {}, room, 30.);
    const auto& base = original.result["parts"][0];
    request.object_id = base["object_id"].get<std::string>();
    const std::vector<AI::PlacedPart> existing{{"base", request.object_id, base["volume_id"].get<std::string>()}};
    request.parts = {"base", "lid"};
    auto edit = AI::prepare_generated_parts(original.model, {{"base", make_cube(80, 80, 2)}, {"lid", make_cube(10, 10, 2)}},
                                            request, existing, room, 30.);
    REQUIRE(edit.model.objects.size() == 2);
    CHECK_FALSE(edit.result["parts"][1].contains("placed"));
    const auto enlarged = edit.model.objects[0]->instance_bounding_box(0);
    const auto lid      = edit.model.objects[1]->instance_bounding_box(0);
    CHECK_FALSE(enlarged.overlap(lid));

    // Removing the base frees its former spot.
    request.parts = {"lid"};
    auto replaced = AI::prepare_generated_parts(original.model, {{"lid", make_cube(10, 10, 2)}}, request, existing, room, 30.);
    REQUIRE(replaced.model.objects.size() == 1);
    CHECK_THAT(replaced.model.objects.front()->instance_bounding_box(0).center().x(), WithinAbs(100., 1e-4));
    CHECK_THAT(replaced.model.objects.front()->instance_bounding_box(0).center().y(), WithinAbs(100., 1e-4));
}

TEST_CASE("Discard of a generated design protects later edits and restores whole objects", "[AIPrintAssistant][fast]")
{
    AI::PlateRoom room;
    room.plate = BoundingBoxf(Vec2d(0., 0.), Vec2d(200., 200.));
    AI::GenerateModelRequest request{"Case", "part = \"all\";", "", {"base", "lid"}};
    auto original = AI::prepare_generated_parts(Model(), {{"base", make_cube(40, 30, 2)}, {"lid", make_cube(20, 20, 2)}},
                                                request, {}, room, 30.);
    auto& model = original.model;
    auto* base  = model.objects[0];
    auto* lid   = model.objects[1];
    auto* part  = base->volumes[0];
    AI::GeneratedDiscard initial(Model(), original.result["parts"]);
    initial.remember_result(model);
    REQUIRE(initial.prepare(model).has_value());
    SECTION("Added volume prevents removal")
    {
        base->add_volume(make_cube(3, 3, 3), ModelVolumeType::MODEL_PART, false)->name = "Extra";
        CHECK_FALSE(initial.prepare(model).has_value());
    }
    SECTION("Moving or configuring an object prevents removal")
    {
        Model moved = model;
        moved.objects.front()->instances.front()->set_offset(Vec3d(22., 30., 0.));
        CHECK_FALSE(initial.prepare(moved).has_value());
        part->config.set("extruder", 2);
        CHECK_FALSE(initial.prepare(model).has_value());
    }
    SECTION("Painting prevents removal")
    {
        TriangleSelector selector(part->mesh());
        selector.set_facet(0, EnforcerBlockerType::Extruder3);
        part->mmu_segmentation_facets.set(selector);
        CHECK_FALSE(initial.prepare(model).has_value());
    }
    SECTION("Discard restores removed and rebuilt parts while keeping unrelated changes")
    {
        const std::vector<AI::PlacedPart> existing{
            {"base", std::to_string(base->id().id), std::to_string(part->id().id)},
            {"lid", std::to_string(lid->id().id), std::to_string(lid->volumes[0]->id().id)}};
        auto* extra = base->add_volume(make_cube(3, 3, 3), ModelVolumeType::MODEL_PART, false);
        extra->name = "Extra";
        base->add_instance()->set_offset(Vec3d(40., 55., 0.));
        part->config.set("extruder", 2);
        TriangleSelector selector(part->mesh());
        selector.set_facet(0, EnforcerBlockerType::Extruder3);
        part->mmu_segmentation_facets.set(selector);
        request.object_id = existing[1].object_id;
        for (bool remove : {true, false}) {
            std::vector<AI::GeneratedPart> built{{"lid", make_cube(20, 20, 2)}};
            request.parts = {"lid"};
            if (!remove) {
                built.push_back({"base", make_cube(35, 30, 2)});
                request.parts.push_back("base");
            }
            auto edit = AI::prepare_generated_parts(model, std::move(built), request, existing, room, 30.);
            AI::GeneratedDiscard rollback(model, edit.result["parts"]);
            rollback.remember_result(edit.model);
            edit.model.objects.back()->name = "Renamed lid";
            edit.model.add_object("Other", "", make_cube(4, 4, 4))->add_instance();
            auto restored = rollback.prepare(edit.model);
            REQUIRE(restored.has_value());
            REQUIRE(restored->model.objects.size() == 3);
            const auto* back = restored->model.objects[0];
            CHECK(back->get_model() == &restored->model);
            CHECK(back->id() == base->id());
            REQUIRE(back->volumes.size() == 2);
            CHECK(back->volumes[0]->id() == part->id());
            CHECK(back->volumes[0]->is_mm_painted());
            CHECK(back->volumes[0]->extruder_id() == 2);
            CHECK(back->volumes[1]->name == "Extra");
            CHECK(back->volumes[1]->id() == extra->id());
            REQUIRE(back->instances.size() == 2);
            for (size_t i = 0; i < 2; ++i)
                CHECK(back->instances[i]->get_matrix().matrix().isApprox(base->instances[i]->get_matrix().matrix()));
            CHECK(restored->model.objects[1]->name == "Renamed lid");
            CHECK(restored->model.objects[2]->name == "Other");
            if (remove)
                CHECK_FALSE(rollback.prepare(model).has_value());
        }
    }
}

TEST_CASE("Assistant remembers which part of a design an object is", "[AIPrintAssistant][fast]")
{
    Model model;
    auto* object = model.add_object();
    auto* volume = object->add_volume(make_cube(10, 10, 10));
    AI::GeneratedModels sources;
    const auto          set = sources.new_set();
    CHECK(set != 0);
    CHECK(sources.new_set() != set);
    AI::GeneratedModels::Source source;
    source.name  = "Case";
    source.code  = "part = \"all\";";
    source.part  = "lid";
    source.parts = {"box", "lid"};
    source.set   = set;
    sources.record(*volume, source);
    REQUIRE(sources.find(*volume) != nullptr);
    CHECK(sources.find(*volume)->part == "lid");
    CHECK(sources.find(*volume)->parts.size() == 2);
    CHECK(sources.find(*volume)->set == set);
    // A design that is one solid has no part name and no set.
    auto* other = model.add_object()->add_volume(make_cube(5, 5, 5));
    sources.record(*other, "Peg", "cube(5);");
    CHECK(sources.find(*other)->part.empty());
    CHECK(sources.find(*other)->set == 0);
}

// The way up is chosen where the mesh is built, off the window's thread: auto-orient takes seconds on
// a dense mesh. Import takes what came with the mesh and does not work it out again.
TEST_CASE("Assistant takes the way up that came with a part's mesh", "[AIPrintAssistant][fast]")
{
    TriangleMesh t = make_cube(10, 10, 20);
    t.translate(15.f, 0.f, 0.f);
    TriangleMesh bar = make_cube(40, 10, 5);
    bar.translate(0.f, 0.f, 20.f);
    t.merge(bar);
    Model         model;
    AI::PlateRoom room;
    room.plate = BoundingBoxf(Vec2d(0., 0.), Vec2d(200., 200.));
    const AI::GenerateModelRequest request{"Handle", "cube(1);", "", {}};

    // Stopped at once, auto-orient adds nothing, and the axis directions still lay a T down.
    AI::GeneratedPart ready{"", t};
    ready.way = AI::best_orientation(t.its, 30., true, [] { return true; });
    REQUIRE(ready.way->turned);
    CHECK(ready.way->reason == "needs_supports");
    const Vec3d up   = ready.way->rotation.transpose() * Vec3d::UnitZ();
    const auto  laid = AI::prepare_generated_parts(model, {ready}, request, {}, room, 30.);
    REQUIRE(laid.result["parts"].size() == 1);
    const auto& turned = laid.result["parts"][0]["turned"];
    CHECK(turned["reason"] == "needs_supports");
    for (int axis = 0; axis < 3; ++axis)
        CHECK_THAT(turned["program_up"][axis].get<double>(), WithinAbs(up[axis], 0.006));
    CHECK_THAT(laid.model.objects.front()->instance_bounding_box(0).size().z(), WithinAbs(10., 1e-4));

    // A way up that says to leave the part as drawn is obeyed, whatever the mesh would have asked for.
    AI::GeneratedPart kept{"", t};
    kept.way            = AI::PrintOrientation{};
    const auto as_drawn = AI::prepare_generated_parts(model, {kept}, request, {}, room, 30.);
    CHECK_FALSE(as_drawn.result["parts"][0].contains("turned"));
    CHECK_THAT(as_drawn.model.objects.front()->instance_bounding_box(0).size().z(), WithinAbs(25., 1e-4));
}

// Run with: ai_print_assistant_tests "[.timing]"
// Where the time goes when a dense generated part is put on the plate. A ball is the worst case for
// the convex hull every volume gets: all of its points lie on the hull.
TEST_CASE("Assistant import of a dense generated part is timed", "[.timing]")
{
    for (const int sectors : {100, 700, 990}) {
        const TriangleMesh ball = make_sphere(20., 2. * PI / sectors);
        auto               since = std::chrono::steady_clock::now();
        auto               lap   = [&] {
            const auto now = std::chrono::steady_clock::now();
            const auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count();
            since          = now;
            return std::to_string(ms) + " ms";
        };
        std::string line = std::to_string(ball.facets_count()) + " triangles: ";
        AI::GeneratedPart part{"", ball};
        part.way = AI::best_orientation(ball.its, 30.);
        line += "way up " + lap();
        const auto hull = ball.convex_hull_3d();
        line += ", convex hull alone " + lap();
        const auto print = AI::mesh_fingerprint(ball.its);
        line += ", fingerprint " + lap();
        Model         model;
        AI::PlateRoom room;
        room.plate      = BoundingBoxf(Vec2d(0., 0.), Vec2d(200., 200.));
        const auto edit = AI::prepare_generated_parts(model, {part}, {"Ball", "sphere(20);", "", {}}, {}, room, 30.);
        line += ", import with the way up given " + lap();
        WARN(line);
        CHECK(edit.model.objects.size() == 1);
        CHECK(print != 0);
        CHECK_FALSE(hull.empty());
    }
}

TEST_CASE("Assistant skips uncertain polyhedra and diagnoses definite literal face errors", "[AIPrintAssistant]")
{
    const std::string points = "[[0,0,0],[6,0,0],[0,6,0],[0,0,6]]";
    const std::string valid = "[[0,1,2],[0,3,1],[0,2,3],[1,3,2]]";
    const std::string backwards = "[[2,1,0],[1,3,0],[3,2,0],[2,3,1]]";
    const auto solid = [&](const std::string& faces) { return "polyhedron(" + points + "," + faces + ");"; };
    const auto issue = [](const std::string& code) { return AI::openscad_geometry_issue(code).value_or(""); };
    const auto bad = solid(backwards);
    CHECK(issue(solid(valid)).empty());
    CHECK_THAT(issue(bad), Catch::Matchers::ContainsSubstring("clockwise"));
    CHECK(issue("show_label = 2 != 3; " + bad) == issue(bad));
    CHECK(issue("show_label = 2 != 3; !cube(2); " + bad).empty());
    CHECK_THAT(issue(solid("[[2,1,0],[0,3,1],[0,2,3],[1,3,2]]")), Catch::Matchers::ContainsSubstring("same direction"));
    CHECK_THAT(issue(solid("[[0,1,2],[0,3,1],[0,2,3]]")), Catch::Matchers::ContainsSubstring("only once"));

    SECTION("The source can draw a helper inside a boolean operation")
    {
        const std::string wedge = R"(
            $fn = 64;
            module body() {
                polyhedron(
                    points = [[0,0,0],[60,0,0],[60,36,0],[0,36,0],[0,0,4],[0,36,4],[60,0,24],[60,36,24]],
                    faces = [[0,3,2,1],[4,6,7,5],[0,1,6,4],[3,5,7,2],[0,4,5,3],[1,2,7,6]]
                );
            }
            module hole(cx) { translate([cx,9,-1]) cylinder(r=3,h=30); }
        )";
        CHECK(issue(wedge + "cube(1);").empty());
        CHECK_THAT(issue(wedge + "difference() { body(); hole(14); hole(46); }"), Catch::Matchers::ContainsSubstring("clockwise"));
        CHECK(issue(wedge + "if (false) { body(); } else cube(1);").empty());
    }
    SECTION("An inward-facing cavity is an intentional second shell")
    {
        const std::string nested =
            "polyhedron(points=[[0,0,0],[6,0,0],[0,6,0],[0,0,6],[1,1,1],[2,1,1],[1,2,1],[1,1,2]],"
            "faces=[[0,1,2],[0,3,1],[0,2,3],[1,3,2],[6,5,4],[5,7,4],[7,6,4],[6,7,5]]);";
        CHECK(issue(nested).empty());
        CHECK(issue("difference(){" + solid(valid) + solid(valid) + "}").empty());
    }
    SECTION("Ambiguous, inactive and computed geometry is deferred to OpenSCAD")
    {
        CHECK(issue("/* } " + bad + " */ // " + bad + "\n cube(1);").empty());
        CHECK(issue("echo(\"quoted \\\"; " + bad + "\"); cube(1);").empty());
        CHECK(issue("if (false) " + bad + "else cube(1);").empty());
        CHECK(issue("for(i=[]) {" + bad + "}").empty());
        CHECK(issue("*" + bad + "cube(1);").empty());
        CHECK(issue("!cube(1);" + bad).empty());
        CHECK(issue("module unused() {" + bad + "} cube(1);").empty());
        CHECK(issue("module polyhedron(a,b) { cube(1); } " + bad).empty());
        CHECK(issue("polyhedron(points=" + points + ", faces=dynamic);").empty());
        CHECK(issue("polyhedron(points=[[0,0,z],[6,0,0],[0,6,0],[0,0,6]], faces=" + backwards + ");").empty());
        CHECK(issue("polyhedron([[0,0,0],[6,0,0],[0,6,0],[0,0,6],[0,0,0]]," + backwards + ");").empty());
        CHECK(issue("polyhedron([[0,0,0],[6,0,0],[0,6,0],[0,0,6],[3,0,0]],[[0,4,1,2],[0,3,1],[0,2,3],[1,3,2]]);").empty());
        CHECK(issue(std::string(AI::MAX_OPENSCAD_CODE_BYTES, ' ') + bad).empty());
    }
}
