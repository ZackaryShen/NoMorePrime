#include "AIDesignViews.hpp"
#include "AIGeneratedModel.hpp"
#include <boost/beast/core/detail/base64.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <miniz.h>

namespace Slic3r::AIPrintAssistant {
namespace {
using Parts = std::vector<std::pair<const TriangleMesh*, Transform3d>>;
using RGB   = std::array<unsigned char, 3>;

constexpr int PANEL = 384, SIDE = 2 * PANEL, SAMPLES = 2, GRID = SAMPLES * PANEL;
constexpr RGB PAPER{248, 250, 252};
constexpr std::array<RGB, 8> COLOURS = {{{54, 140, 191}, {236, 151, 67}, {49, 172, 143}, {157, 121, 206},
                                        {220, 95, 97}, {159, 179, 69}, {85, 104, 170}, {200, 114, 158}}};
static_assert(MAX_MODEL_PARTS <= COLOURS.size() && MAX_MODEL_PARTS <= 8);

struct Sample
{
    float   depth = -std::numeric_limits<float>::infinity();
    float   light = 0.f;
    uint8_t part  = 0; // 1-based; zero is the background
    uint8_t cut   = 0; // one parity bit per part at the middle of the front view
};

struct Renderer
{
    const std::function<void()>& cancelled;
    std::vector<Sample>          samples = std::vector<Sample>(GRID * GRID);
    std::vector<RGB>             sheet   = std::vector<RGB>(SIDE * SIDE, PAPER);
    // Bound the work even for a mesh with many overlapping, full-screen faces.
    size_t work = 0, next_check = 0;

    void account(size_t units)
    {
        work += units;
        if (work < next_check)
            return;
        if (cancelled)
            cancelled();
        if (work > 160000000)
            throw std::runtime_error("The design is too complex for a preview image.");
        next_check = work + 65536;
    }

    // A half-open span of sample centres counts a ray on a shared edge once.
    // Reserve a one-sample border for the outline filter even if fitting lost precision.
    static int start(double v) { return std::clamp(int(std::ceil(v - 0.5)), 1, GRID - 1); }

    void triangle(Vec3d a, Vec3d b, Vec3d c, size_t part, bool section)
    {
        if (a.y() > b.y()) std::swap(a, b);
        if (b.y() > c.y()) std::swap(b, c);
        if (a.y() > b.y()) std::swap(a, b);
        const int first = start(a.y()), last = start(c.y());
        if (first == last)
            return;
        Vec3d n = (b - a).cross(c - a);
        if (n.z() == 0.)
            return;
        // Screen coordinates are right, down, toward the eye. Light from upper left.
        n.normalize();
        if (n.z() < 0.)
            n = -n;
        const float light = float(0.54 + 0.5 * std::max(0., n.dot(Vec3d(-0.4, -0.6, 0.69))) + 0.08 * n.z());
        for (int y = first; y < last; ++y) {
            const auto edge = [at = y + 0.5](const Vec3d& u, const Vec3d& v) -> Vec3d {
                return u + (v - u) * ((at - u.y()) / (v.y() - u.y()));
            };
            Vec3d left = edge(a, c), right = y + 0.5 < b.y() ? edge(a, b) : edge(b, c);
            if (left.x() > right.x())
                std::swap(left, right);
            const int begin = start(left.x()), end = start(right.x());
            account(4 + end - begin);
            if (begin == end)
                continue;
            const double step = (right.z() - left.z()) / (right.x() - left.x());
            double       z    = left.z() + (begin + 0.5 - left.x()) * step;
            for (int x = begin; x < end; ++x, z += step) {
                auto& s = samples[y * GRID + x];
                // Parity in front of the section plane leaves cavities open. Count
                // each part separately so overlapping parts do not cancel out.
                if (section && z >= 0.)
                    s.cut ^= uint8_t(1u << part);
                if (z > s.depth) {
                    s.depth = float(z);
                    s.light = light;
                    s.part  = uint8_t(part + 1);
                }
            }
        }
    }

    RGB colour(int x, int y, bool section) const
    {
        const int i = y * GRID + x;
        const auto& s = samples[i];
        if (section ? !s.cut : !s.part)
            return PAPER;
        size_t part = s.part - 1;
        double light = s.light;
        if (section) {
            part = 0;
            while (!(s.cut & (1u << part)))
                ++part;
            light = (x + y) % 20 < 4 ? 0.77 : 1.05;
        }
        // The fit leaves a margin around every occupied sample. Draw outlines at
        // part boundaries and depth discontinuities without outlining the triangles.
        for (const int offset : {-GRID, -1, 1, GRID}) {
            const auto& other = samples[i + offset];
            if (section ? s.cut != other.cut : s.part != other.part || s.depth - other.depth > 4.f) {
                light *= 0.55;
                break;
            }
        }
        RGB rgb = COLOURS[part];
        for (auto& channel : rgb)
            channel = static_cast<unsigned char>(std::min(255., std::round(channel * light)));
        return rgb;
    }

    void paint(int col, int row, bool section)
    {
        for (int y = 0; y < PANEL; ++y) {
            account(GRID * SAMPLES);
            for (int x = 0; x < PANEL; ++x) {
                std::array<int, 3> sum{};
                for (int dy = 0; dy < SAMPLES; ++dy)
                    for (int dx = 0; dx < SAMPLES; ++dx) {
                        const RGB c = colour(x * SAMPLES + dx, y * SAMPLES + dy, section);
                        for (size_t i = 0; i < 3; ++i)
                            sum[i] += c[i];
                    }
                auto& pixel = sheet[(row * PANEL + y) * SIDE + col * PANEL + x];
                for (size_t i = 0; i < 3; ++i)
                    pixel[i] = static_cast<unsigned char>(sum[i] / (SAMPLES * SAMPLES));
            }
        }
    }

    void view(const Parts& parts, const Vec3d& eye, const Vec3d& right, int col, int row, bool section = false)
    {
        std::fill(samples.begin(), samples.end(), Sample{});
        Transform3d camera = Transform3d::Identity();
        camera.linear().row(0) = right.normalized().transpose();
        camera.linear().row(1) = right.cross(eye).normalized().transpose();
        camera.linear().row(2) = eye.normalized().transpose();
        BoundingBoxf3 box;
        for (const auto& [mesh, pose] : parts) {
            const Transform3d transform = camera * pose;
            for (const auto& v : mesh->its.vertices) {
                account(4);
                const Vec3d p = transform * v.cast<double>();
                if (!p.allFinite() || p.cwiseAbs().maxCoeff() > 1e9)
                    throw std::runtime_error("Invalid coordinates for the design preview.");
                box.merge(p);
            }
        }
        const double extent = std::max(box.size().x(), box.size().y());
        if (extent < 1e-8)
            throw std::runtime_error("The design has no visible extent.");
        const double scale = 0.88 * GRID / extent;
        const Vec3d centre = box.center();
        std::vector<Vec3d> projected;
        for (size_t part = 0; part < parts.size(); ++part) {
            const auto& [mesh, pose] = parts[part];
            const Transform3d transform = camera * pose;
            projected.clear();
            projected.reserve(mesh->its.vertices.size());
            for (const auto& v : mesh->its.vertices) {
                account(4);
                projected.emplace_back((transform * v.cast<double>() - centre) * scale + Vec3d(GRID / 2., GRID / 2., 0.));
            }
            for (const auto& f : mesh->its.indices) {
                account(12);
                if (f.minCoeff() < 0 || size_t(f.maxCoeff()) >= projected.size())
                    throw std::runtime_error("A design face refers to a missing vertex.");
                triangle(projected[f[0]], projected[f[1]], projected[f[2]], part, section);
            }
        }
        paint(col, row, false);
        if (section)
            paint(1, 1, true);
    }
};
} // namespace

std::string design_view_png(const Parts& parts, const std::function<void()>& cancelled, bool top_view)
{
    if (parts.empty() || parts.size() > MAX_MODEL_PARTS)
        throw std::runtime_error("Invalid number of parts for the design preview.");
    for (const auto& [mesh, pose] : parts)
        if (!mesh || mesh->its.indices.empty() || mesh->its.vertices.empty() || mesh->its.indices.size() > MAX_GENERATED_TRIANGLES ||
            mesh->its.vertices.size() > 3 * MAX_GENERATED_TRIANGLES || !pose.matrix().allFinite())
            throw std::runtime_error("Invalid or oversized mesh for the design preview.");

    Renderer renderer{cancelled};
    renderer.view(parts, -Vec3d::UnitY(), Vec3d::UnitX(), 0, 0, !top_view);
    renderer.view(parts, Vec3d::UnitX(), Vec3d::UnitY(), 1, 0);
    renderer.view(parts, Vec3d(1., -1., 1.), Vec3d(1., 1., 0.), 0, 1);
    if (top_view)
        renderer.view(parts, Vec3d::UnitZ(), Vec3d::UnitX(), 1, 1);
    for (int i = 0; i < SIDE; ++i)
        renderer.sheet[PANEL * SIDE + i] = renderer.sheet[i * SIDE + PANEL] = RGB{203, 213, 225};
    if (cancelled)
        cancelled();
    size_t bytes = 0;
    static_assert(sizeof(RGB) == 3);
    std::unique_ptr<void, decltype(&mz_free)> png(
        tdefl_write_image_to_png_file_in_memory_ex(renderer.sheet.data(), SIDE, SIDE, 3, &bytes, MZ_DEFAULT_LEVEL, 0), mz_free);
    if (!png || !bytes)
        throw std::runtime_error("Could not encode the design preview.");
    if (cancelled)
        cancelled();
    namespace b64 = boost::beast::detail::base64;
    std::string result(b64::encoded_size(bytes), '\0');
    result.resize(b64::encode(result.data(), png.get(), bytes));
    return result;
}

} // namespace Slic3r::AIPrintAssistant
