#include "ConflictChecker.hpp"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <map>
#include <functional>

namespace Slic3r {

namespace RasterizationImpl {
using IndexPair = std::pair<int64_t, int64_t>;
using Grids     = std::vector<IndexPair>;

inline IndexPair point_map_grid_index(const Point &pt, int64_t xdist, int64_t ydist)
{
    auto x = pt.x() / xdist;
    auto y = pt.y() / ydist;
    return std::make_pair(x, y);
}

inline bool nearly_equal(const Point &p1, const Point &p2) { return std::abs(p1.x() - p2.x()) < SCALED_EPSILON && std::abs(p1.y() - p2.y()) < SCALED_EPSILON; }

inline Grids line_rasterization(const Line &line, int64_t xdist = scale_(1), int64_t ydist = scale_(1))
{
    Grids     res;
    Point     rayStart     = line.a;
    Point     rayEnd       = line.b;
    IndexPair currentVoxel = point_map_grid_index(rayStart, xdist, ydist);
    IndexPair firstVoxel   = currentVoxel;
    IndexPair lastVoxel    = point_map_grid_index(rayEnd, xdist, ydist);

    Point ray = rayEnd - rayStart;

    double stepX = ray.x() >= 0 ? 1 : -1;
    double stepY = ray.y() >= 0 ? 1 : -1;

    double nextVoxelBoundaryX = (currentVoxel.first + stepX) * xdist;
    double nextVoxelBoundaryY = (currentVoxel.second + stepY) * ydist;

    if (stepX < 0) { nextVoxelBoundaryX += xdist; }
    if (stepY < 0) { nextVoxelBoundaryY += ydist; }

    double tMaxX = ray.x() != 0 ? (nextVoxelBoundaryX - rayStart.x()) / ray.x() : DBL_MAX;
    double tMaxY = ray.y() != 0 ? (nextVoxelBoundaryY - rayStart.y()) / ray.y() : DBL_MAX;

    double tDeltaX = ray.x() != 0 ? static_cast<double>(xdist) / ray.x() * stepX : DBL_MAX;
    double tDeltaY = ray.y() != 0 ? static_cast<double>(ydist) / ray.y() * stepY : DBL_MAX;

    res.push_back(currentVoxel);

    double tx = tMaxX;
    double ty = tMaxY;

    while (lastVoxel != currentVoxel) {
        if (lastVoxel.first == currentVoxel.first) {
            for (int64_t i = currentVoxel.second; i != lastVoxel.second; i += (int64_t) stepY) {
                currentVoxel.second += (int64_t) stepY;
                res.push_back(currentVoxel);
            }
            break;
        }
        if (lastVoxel.second == currentVoxel.second) {
            for (int64_t i = currentVoxel.first; i != lastVoxel.first; i += (int64_t) stepX) {
                currentVoxel.first += (int64_t) stepX;
                res.push_back(currentVoxel);
            }
            break;
        }

        if (tx < ty) {
            currentVoxel.first += (int64_t) stepX;
            tx += tDeltaX;
        } else {
            currentVoxel.second += (int64_t) stepY;
            ty += tDeltaY;
        }
        res.push_back(currentVoxel);
        if (res.size() >= 100000) { // bug
            assert(0);
        }
    }

    return res;
}
} // namespace RasterizationImpl

namespace {
// Record each layer's actual vertical interval. The next layer in another
// object may be above a gap, or may start partway through this layer.
struct PrintedLayer
{
    const void*    owner;
    Point          offset;
    ExtrusionLayer extrusion;
};

struct ConflictSlice
{
    coordf_t                         bottom_z;
    std::vector<const PrintedLayer*> layers;
    ConflictComputeOpt               conflict;

    ConflictComputeOpt check() const
    {
        if (layers.size() < 2 || std::all_of(layers.begin() + 1, layers.end(),
                [&](const PrintedLayer* layer) { return layer->owner == layers.front()->owner; }))
            return {};

        LineWithIDs lines;
        for (const PrintedLayer* layer : layers) {
            for (const ExtrusionPath& path : layer->extrusion.paths) {
                if (path.is_force_no_extrusion())
                    continue;
                for (Line& line : path.polyline.lines()) {
                    line.translate(layer->offset);
                    lines.emplace_back(line, layer->owner, path.role());
                }
            }
        }
        return ConflictChecker::find_inter_of_lines(lines);
    }
};

// A new overlap can only begin at a layer bottom. Ignore roundoff at
// touching faces and preserve the original object/region order within a slice.
std::vector<ConflictSlice> conflict_slices(const std::vector<PrintedLayer>& layers)
{
    std::vector<coordf_t> starts;
    starts.reserve(layers.size());
    for (const PrintedLayer& layer : layers)
        starts.push_back(layer.extrusion.bottom_z);
    std::sort(starts.begin(), starts.end());

    std::vector<ConflictSlice> slices;
    for (coordf_t z : starts)
        if (slices.empty() || z - slices.back().bottom_z >= EPSILON)
            slices.push_back({z, {}, {}});

    for (const PrintedLayer& layer : layers) {
        auto slice = std::lower_bound(slices.begin(), slices.end(), layer.extrusion.bottom_z,
            [](const ConflictSlice& s, coordf_t z) { return z - s.bottom_z >= EPSILON; });
        for (; slice != slices.end() && layer.extrusion.top_z - slice->bottom_z > EPSILON; ++slice)
            slice->layers.push_back(&layer);
    }
    return slices;
}
} // namespace

void getExtrusionPathsFromEntity(const ExtrusionEntityCollection *entity, ExtrusionPaths &paths)
{
    std::function<void(const ExtrusionEntityCollection *, ExtrusionPaths &)> getExtrusionPathImpl = [&](const ExtrusionEntityCollection *entity, ExtrusionPaths &paths) {
        for (auto entityPtr : entity->entities) {
            if (const ExtrusionEntityCollection *collection = dynamic_cast<ExtrusionEntityCollection *>(entityPtr)) {
                getExtrusionPathImpl(collection, paths);
            } else if (const ExtrusionPath *path = dynamic_cast<ExtrusionPath *>(entityPtr)) {
                paths.push_back(*path);
            } else if (const ExtrusionMultiPath *multipath = dynamic_cast<ExtrusionMultiPath *>(entityPtr)) {
                for (const ExtrusionPath &path : multipath->paths) { paths.push_back(path); }
            } else if (const ExtrusionLoop *loop = dynamic_cast<ExtrusionLoop *>(entityPtr)) {
                for (const ExtrusionPath &path : loop->paths) { paths.push_back(path); }
            }
        }
    };
    getExtrusionPathImpl(entity, paths);
}

ExtrusionLayers getExtrusionPathsFromLayer(const LayerRegionPtrs layerRegionPtrs)
{
    ExtrusionLayers perimeters; // periments and infills
    perimeters.resize(layerRegionPtrs.size());
    int i = 0;
    for (LayerRegion *regionPtr : layerRegionPtrs) {
        perimeters[i].bottom_z = regionPtr->layer()->bottom_z();
        perimeters[i].top_z    = regionPtr->layer()->print_z;
        getExtrusionPathsFromEntity(&regionPtr->perimeters, perimeters[i].paths);
        getExtrusionPathsFromEntity(&regionPtr->fills, perimeters[i].paths);
        ++i;
    }
    return perimeters;
}

ExtrusionLayer getExtrusionPathsFromSupportLayer(SupportLayer *supportLayer)
{
    ExtrusionLayer el;
    getExtrusionPathsFromEntity(&supportLayer->support_fills, el.paths);
    el.bottom_z = supportLayer->bottom_z();
    el.top_z    = supportLayer->print_z;
    return el;
}

ObjectExtrusions getAllLayersExtrusionPathsFromObject(PrintObject *obj)
{
    ObjectExtrusions oe;

    for (auto layerPtr : obj->layers()) {
        auto perimeters = getExtrusionPathsFromLayer(layerPtr->regions());
        oe.perimeters.insert(oe.perimeters.end(), perimeters.begin(), perimeters.end());
    }

    for (auto supportLayerPtr : obj->support_layers()) { oe.support.push_back(getExtrusionPathsFromSupportLayer(supportLayerPtr)); }

    return oe;
}

ConflictComputeOpt ConflictChecker::find_inter_of_lines(const LineWithIDs &lines)
{
    using namespace RasterizationImpl;
    std::map<IndexPair, std::vector<int>> indexToLine;

    for (int i = 0; i < lines.size(); ++i) {
        const LineWithID &l1      = lines[i];
        auto              indexes = line_rasterization(l1._line);
        for (auto index : indexes) {
            const auto &possibleIntersectIdxs = indexToLine[index];
            for (auto possibleIntersectIdx : possibleIntersectIdxs) {
                const LineWithID &l2 = lines[possibleIntersectIdx];
                if (auto interRes = line_intersect(l1, l2); interRes.has_value()) { return interRes; }
            }
            indexToLine[index].push_back(i);
        }
    }
    return {};
}

ConflictResultOpt ConflictChecker::find_inter_of_lines_in_diff_objs(PrintObjectPtrs                      objs,
                                                                    std::optional<const FakeWipeTower *> wtdptr) // find the first intersection point of lines in different objects
{
    if (objs.size() <= 1 && !wtdptr) { return {}; }
    std::vector<PrintedLayer> layers;
    const auto append = [&](ExtrusionLayers& stack, const void* owner, Point offset) {
        for (ExtrusionLayer& layer : stack)
            if (!layer.paths.empty())
                layers.push_back({owner, offset, std::move(layer)});
    };

    if (wtdptr) {
        const auto* tower = *wtdptr;
        auto walls = tower->getTrueExtrusionLayersFromWipeTower();
        append(walls, tower, {tower->plate_origin.x(), tower->plate_origin.y()});
    }
    for (PrintObject* obj : objs) {
        auto paths = getAllLayersExtrusionPathsFromObject(obj);
        const Point offset = obj->instances().front().shift;
        append(paths.perimeters, obj, offset);
        append(paths.support, obj, offset);
    }

    // Workers own disjoint slices in increasing Z order. Only the first
    // intersection per range can win, regardless of task completion order.
    auto slices = conflict_slices(layers);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, slices.size()), [&](tbb::blocked_range<size_t> range) {
        for (size_t i = range.begin(); i < range.end(); ++i) {
            slices[i].conflict = slices[i].check();
            if (slices[i].conflict)
                break;
        }
    });

    const auto first = std::find_if(slices.begin(), slices.end(), [](const ConflictSlice& s) { return s.conflict.has_value(); });
    if (first != slices.end()) {
        const void* ptr1 = first->conflict->_obj1;
        const void* ptr2 = first->conflict->_obj2;
        const float conflictPrintZ = static_cast<float>(first->bottom_z);
        if (wtdptr.has_value()) {
            const FakeWipeTower *wtdp = wtdptr.value();
            if (ptr1 == wtdp || ptr2 == wtdp) {
                if (ptr2 == wtdp) { std::swap(ptr1, ptr2); }
                const PrintObject *obj2 = reinterpret_cast<const PrintObject *>(ptr2);
                return std::make_optional<ConflictResult>("WipeTower", obj2->model_object()->name, conflictPrintZ, nullptr, ptr2);
            }
        }
        const PrintObject *obj1 = reinterpret_cast<const PrintObject *>(ptr1);
        const PrintObject *obj2 = reinterpret_cast<const PrintObject *>(ptr2);
        return std::make_optional<ConflictResult>(obj1->model_object()->name, obj2->model_object()->name, conflictPrintZ, ptr1, ptr2);
    } else
        return {};
}

ConflictComputeOpt ConflictChecker::line_intersect(const LineWithID &l1, const LineWithID &l2)
{
    constexpr double SUPPORT_THRESHOLD = 100;  // this large almost disables conflict check of supports
    constexpr double OTHER_THRESHOLD   = 0.01;
    if (l1._id == l2._id) { return {}; } // return true if lines are from same object
    Point inter;
    bool  intersect = l1._line.intersection(l2._line, &inter);

    if (intersect) {
        double dist1 = std::min(unscale(Point(l1._line.a - inter)).norm(), unscale(Point(l1._line.b - inter)).norm());
        double dist2 = std::min(unscale(Point(l2._line.a - inter)).norm(), unscale(Point(l2._line.b - inter)).norm());
        double dist  = std::min(dist1, dist2);
        ExtrusionRole r1        = l1._role;
        ExtrusionRole r2        = l2._role;
        bool          both_support = r1 == ExtrusionRole::erSupportMaterial || r1 == ExtrusionRole::erSupportMaterialInterface || r1 == ExtrusionRole::erSupportTransition;
        both_support = both_support && ( r2 == ExtrusionRole::erSupportMaterial || r2 == ExtrusionRole::erSupportMaterialInterface || r2 == ExtrusionRole::erSupportTransition);
        if (dist > (both_support ? SUPPORT_THRESHOLD:OTHER_THRESHOLD)) {
            // the two lines intersects if dist>0.01mm for regular lines, and if dist>1mm for both supports
            return std::make_optional<ConflictComputeResult>(l1._id, l2._id);
        }
    }
    return {};
}

} // namespace Slic3r
