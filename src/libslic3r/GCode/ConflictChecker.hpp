#ifndef slic3r_ConflictChecker_hpp_
#define slic3r_ConflictChecker_hpp_

#include "../Utils.hpp"
#include "../Model.hpp"
#include "../Print.hpp"
#include "../Layer.hpp"

#include <vector>
#include <optional>

namespace Slic3r {

struct LineWithID
{
    Line          _line;
    const void *  _id;
    ExtrusionRole _role;

    LineWithID(const Line &line, const void* id, ExtrusionRole role) : _line(line), _id(id), _role(role) {}
};

using LineWithIDs = std::vector<LineWithID>;

struct ExtrusionLayer
{
    ExtrusionPaths paths;
    coordf_t       bottom_z;
    coordf_t       top_z;
};

enum class ExtrusionLayersType { INFILL, PERIMETERS, SUPPORT, WIPE_TOWER };

struct ExtrusionLayers : public std::vector<ExtrusionLayer>
{
    ExtrusionLayersType type;
};

struct ObjectExtrusions
{
    ExtrusionLayers perimeters;
    ExtrusionLayers support;

    ObjectExtrusions()
    {
        perimeters.type = ExtrusionLayersType::PERIMETERS;
        support.type    = ExtrusionLayersType::SUPPORT;
    }
};

void getExtrusionPathsFromEntity(const ExtrusionEntityCollection *entity, ExtrusionPaths &paths);

ExtrusionLayers getExtrusionPathsFromLayer(const LayerRegionPtrs layerRegionPtrs);

ExtrusionLayer getExtrusionPathsFromSupportLayer(SupportLayer *supportLayer);

ObjectExtrusions getAllLayersExtrusionPathsFromObject(PrintObject *obj);

struct ConflictComputeResult
{
    const void* _obj1;
    const void* _obj2;

    ConflictComputeResult(const void* o1, const void* o2) : _obj1(o1), _obj2(o2) {}
    ConflictComputeResult() = default;
};

using ConflictComputeOpt = std::optional<ConflictComputeResult>;

using ConflictObjName = std::optional<std::pair<std::string, std::string>>;

struct ConflictChecker
{
    static ConflictResultOpt  find_inter_of_lines_in_diff_objs(PrintObjectPtrs objs, std::optional<const FakeWipeTower *> wtdptr);
    static ConflictComputeOpt find_inter_of_lines(const LineWithIDs &lines);
    static ConflictComputeOpt line_intersect(const LineWithID &l1, const LineWithID &l2);
};

} // namespace Slic3r

#endif
