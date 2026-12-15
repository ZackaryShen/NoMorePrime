#include <catch2/catch_test_macros.hpp>
#include "libslic3r/AIDesignViews.hpp"
#include "libslic3r/PNGReadWrite.hpp"
#include <boost/beast/core/detail/base64.hpp>
#include <array>
#include <limits>
#include <stdexcept>

using namespace Slic3r;
namespace AI = Slic3r::AIPrintAssistant;

namespace {
using RGB = std::array<unsigned char, 3>;

struct Sheet
{
    png::ImageColorscale image;

    explicit Sheet(const std::string& encoded)
    {
        namespace b64 = boost::beast::detail::base64;
        std::string bytes(b64::decoded_size(encoded.size()), '\0');
        bytes.resize(b64::decode(bytes.data(), encoded.data(), encoded.size()).first);
        const png::ReadBuf buffer{bytes.data(), bytes.size()};
        REQUIRE(png::is_png(buffer));
        REQUIRE(png::decode_colored_png(buffer, image));
        REQUIRE(image.cols == 768);
        REQUIRE(image.rows == 768);
        REQUIRE(image.bytes_per_pixel == 3);
    }

    RGB at(size_t x, size_t y) const
    {
        // decode_colored_png stores the bottom row first.
        const size_t i = ((image.rows - 1 - y) * image.cols + x) * 3;
        return {image.buf[i], image.buf[i + 1], image.buf[i + 2]};
    }
};
} // namespace

TEST_CASE("Assistant design sheet fits each projection and shows a cavity only in section", "[AIPrintAssistant][fast]")
{
    auto shell = make_cube(20., 8., 12.);
    auto void_mesh = make_cube(8., 4., 6.);
    void_mesh.translate(6.f, 2.f, 3.f);
    void_mesh.flip_triangles();
    shell.merge(void_mesh);
    const Sheet sheet(AI::design_view_png({{&shell, Transform3d::Identity()}}));
    const auto paper = sheet.at(5, 5);
    CHECK(sheet.at(192, 192) != paper);
    CHECK(sheet.at(50, 192) != paper);
    CHECK(sheet.at(192, 50) == paper);
    CHECK(sheet.at(384 + 50, 192) == paper);
    CHECK(sheet.at(384 + 192, 50) != paper);
    CHECK(sheet.at(192, 384 + 192) != paper);
    CHECK(sheet.at(384 + 192, 384 + 192) == paper);
    CHECK(sheet.at(384 + 50, 384 + 192) != paper);
}

TEST_CASE("Assistant design sheet applies assembly poses and resolves depth", "[AIPrintAssistant][fast]")
{
    const auto  cube = make_cube(10., 10., 10.);
    Transform3d pose = Transform3d::Identity();
    pose.translation() = Vec3d(0., -12., 0.);
    const Sheet sheet(AI::design_view_png({{&cube, Transform3d::Identity()}, {&cube, pose}}));
    // The second (orange) cube is in front of the first (blue), at left in the right-side view.
    const auto front = sheet.at(192, 192), left = sheet.at(384 + 100, 192), right = sheet.at(384 + 280, 192);
    CHECK(front[0] > front[2]);
    CHECK(left[0] > left[2]);
    CHECK(right[0] < right[2]);
    CHECK(sheet.at(384 + 192, 192) == sheet.at(5, 5));
    // The section is in the empty space between parts, not the midpoint of each part.
    CHECK(sheet.at(384 + 192, 384 + 192) == sheet.at(5, 5));
}

TEST_CASE("Assistant plan view shows a flat silhouette and the feature on its upper face", "[AIPrintAssistant][fast]")
{
    auto plate = make_cube(20., 8., 1.);
    auto leg   = make_cube(8., 12., 1.);
    leg.translate(0.f, 8.f, 0.f);
    plate.merge(leg);
    const auto marker = make_cube(4., 4., 1.);
    Transform3d pose = Transform3d::Identity();
    pose.translation() = Vec3d(2., 12., 1.);
    // Render the raised marker first so the plate can hide it only if depth is wrong.
    const std::vector<std::pair<const TriangleMesh*, Transform3d>> parts{{&marker, pose}, {&plate, Transform3d::Identity()}};
    const Sheet technical(AI::design_view_png(parts));
    const Sheet plan(AI::design_view_png(parts, {}, true));
    const auto paper = plan.at(5, 5);
    const auto top = [&](int x, int y) { return plan.at(384 + x, 384 + y); };
    // With +X right and +Y up the L opens at the upper right.
    CHECK(top(292, 92) == paper);
    CHECK(top(92, 292) != paper);
    const auto foot = top(292, 292);
    CHECK(foot[0] > foot[2]);
    // The marker is centred at (4, 14) mm on the upper left leg.
    const auto raised = top(91, 124);
    CHECK(raised != paper);
    CHECK(raised[0] < raised[2]);
    CHECK(technical.at(384 + 91, 384 + 124) == paper);
}

TEST_CASE("Assistant design sheet rejects malformed meshes and propagates cancellation", "[AIPrintAssistant][fast]")
{
    auto cube = make_cube(10., 10., 10.);
    const auto identity = Transform3d::Identity();
    CHECK_THROWS_AS(AI::design_view_png({}), std::runtime_error);
    CHECK_THROWS_AS(AI::design_view_png({{nullptr, identity}}), std::runtime_error);
    SECTION("out of range") {
        cube.its.indices.front()[2] = 900;
        CHECK_THROWS_AS(AI::design_view_png({{&cube, identity}}), std::runtime_error);
    }
    SECTION("nonfinite") {
        cube.its.vertices.front().x() = std::numeric_limits<float>::quiet_NaN();
        CHECK_THROWS_AS(AI::design_view_png({{&cube, identity}}), std::runtime_error);
    }
    SECTION("cancel during rasterization") {
        struct Cancelled {};
        int checks = 0;
        CHECK_THROWS_AS(AI::design_view_png({{&cube, identity}}, [&] {
            if (++checks > 1)
                throw Cancelled{};
        }), Cancelled);
        CHECK(checks == 2);
    }
}
