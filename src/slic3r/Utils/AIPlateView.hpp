#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace Slic3r::AIPrintAssistant {

// Convert the square OpenGL thumbnail into the top-down RGB buffer of a same-sized wxImage.
// A cleared framebuffer and ThumbnailData's untouched white buffer both have valid dimensions.
inline bool plate_view_rgb(const std::vector<unsigned char>& pixels, size_t dim, unsigned char* rgb)
{
    if (!rgb || dim == 0 || dim > 1024 || pixels.size() != dim * dim * 4)
        return false;

    constexpr unsigned background = 232;
    bool varied = false;
    auto* out = rgb;
    for (size_t y = 0; y < dim; ++y) {
        const auto* src = pixels.data() + (dim - 1 - y) * dim * 4;
        for (size_t x = 0; x < dim; ++x, src += 4, out += 3) {
            // Resolving multisampled edges against transparent black already weights RGB by coverage.
            const unsigned uncovered = (background * (255 - src[3]) + 127) / 255;
            for (int c = 0; c < 3; ++c)
                out[c] = src[3] == 0 ? background : std::min(255u, src[c] + uncovered);
            if (!varied && (out[0] != rgb[0] || out[1] != rgb[1] || out[2] != rgb[2]))
                varied = true;
        }
    }
    return varied;
}

} // namespace Slic3r::AIPrintAssistant
