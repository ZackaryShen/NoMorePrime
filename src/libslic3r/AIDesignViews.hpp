#pragma once

#include "TriangleMesh.hpp"
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AIPrintAssistant {

// Bare base64 of a 768 x 768 RGB PNG. Each 384 x 384 panel fits the same transformed
// assembly, using orthographic projection and retaining the part colours across views.
// Top left: front from -Y (+X right, +Z up). Top right: right side from +X (+Y right, +Z up).
// Bottom left: isometric from (+X, -Y, +Z). Bottom right: filled XZ section midway
// between the assembly's Y bounds, in the same frame and at the same scale as the front.
// With top_view, the bottom right instead shows the assembly from +Z (+X right, +Y up).
// Input meshes must remain valid during this call. The cancellation callback may throw.
std::string design_view_png(const std::vector<std::pair<const TriangleMesh*, Transform3d>>& parts,
                            const std::function<void()>& cancelled = {}, bool top_view = false);

} // namespace Slic3r::AIPrintAssistant
