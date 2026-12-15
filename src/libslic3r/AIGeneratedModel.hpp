#pragma once

#include "AIModelTools.hpp"
#include "BoundingBox.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <set>

namespace Slic3r::AIPrintAssistant {

// generate_model: the assistant writes OpenSCAD code, the application runs it in
// a separate OpenSCAD process and imports the mesh. The OpenSCAD language cannot
// run programs, use the network or write files. It reads files only through
// import, include, use, surface and the legacy file= and dxf_* forms, which
// check_openscad_code rejects.
struct GenerateModelRequest
{
    std::string name, code, object_id; // Empty ID creates a new design.
    // The parts the program draws one at a time, each an object of its own; empty for one solid.
    std::vector<std::string> parts;
    nlohmann::json design; // original design-space dimensions and explicit assumptions
    std::string alternative_code; // optional second solution to the same contract
    // Application-only audit of inferred probe corrections and locked prompt targets.
    // Never accepted as an argument or trusted from a model response.
    nlohmann::json measurement_sources;
};
bool creative_design(const std::string& prompt);
// Local source-only generation starts from the request, never from a
// model-authored validation object. The regular dimension binder adds probes.
nlohmann::json source_design_contract(const std::string& prompt, const std::vector<std::string>& parts);
void validate_design(const nlohmann::json& design, const std::vector<std::string>& parts);
// For unambiguous single-part requests, preserve explicit functional dimensions
// even when the provider gives only a bounding box. Repairs carry this contract.
void bind_design_dimensions(GenerateModelRequest& request, const std::string& prompt);
// A functional profile from explicit dimensions in the user turn, or an empty
// object if the shape, units or ordering are ambiguous. Shared by prompt and worker.
nlohmann::json design_profile_target(const std::string& prompt);
// Local, per-turn advice. The assistant cannot set numeric locks through this channel.
nlohmann::json design_measurement_hints(const std::string& prompt);
inline constexpr size_t MAX_OPENSCAD_CODE_BYTES = 64 * 1024;
inline constexpr size_t MAX_GENERATED_TRIANGLES = 1000000;
inline constexpr size_t MAX_MODEL_PARTS         = 8;

// A design in several parts is one program that draws one part at a time: it declares part = "all";
// at its top level, and the application builds it once for every name in parts with part set to that
// name. This is the program as it is run for one part. Throws when the program has no such
// assignment at its top level.
std::string part_program(const std::string& code, const std::string& part);
// Part names as the tools take them: 1 to MAX_MODEL_PARTS names of a-z, 0-9 and _, up to 32
// characters, each once. An array written as its own text means the same.
std::vector<std::string> parse_part_names(const nlohmann::json& value);

nlohmann::json       generate_model_schema();
GenerateModelRequest parse_generate_model(const nlohmann::json& arguments);
void                 check_openscad_code(const std::string& code);

// Provable defects in small literal meshes. Dynamic source is left to OpenSCAD.
std::optional<std::string> openscad_geometry_issue(const std::string& code);

// edit_model_code: a change to a generated model names the pieces of its code to
// replace, so that a small change does not send the whole program again. Output is
// the costliest part of a model call, and the code of a part is most of it.
struct CodeEdit
{
    std::string old_text, new_text;
};
struct EditModelRequest
{
    std::string           object_id, name; // an empty name keeps the part's name
    std::vector<CodeEdit> edits;
    // The parts of the program after the edits, when they are to change; without it they stay as they were.
    std::optional<std::vector<std::string>> parts;
    nlohmann::json design;
};
inline constexpr size_t MAX_CODE_EDITS = 16;
nlohmann::json   edit_model_code_schema();
EditModelRequest parse_edit_model_code(const nlohmann::json& arguments);
// The code with the edits made in order. Throws, naming the edit and changing
// nothing, unless its old text occurs exactly once in the code as the edits before
// it left it. Line ends are compared as LF.
std::string apply_code_edits(std::string code, const std::vector<CodeEdit>& edits);

// OpenSCAD's errors, warnings and echo output for the assistant, with the
// temporary folder removed from file names.
std::string openscad_messages(const std::string& log, const std::string& directory);

// How a mesh prints standing one way up, judged by its faces alone: what lies on the plate, what
// faces down further than supports allow, and how tall it is.
struct PrintStance
{
    double flat_area     = 0.; // mm2 of faces lying on the plate
    double overhang_area = 0.; // mm2 of faces above the plate that lean past the support angle
    double height        = 0.;
    bool   flat          = false; // enough lies on the plate to stand on
    bool   supports      = false; // enough hangs over to need supports
    bool   slender       = false; // much taller than it is wide where it stands: it wobbles and comes loose
};
// The way up a generated part prints most easily. The part stays as its program wrote it unless
// another way up is clearly better: the written one has nothing flat on the plate, needs supports
// where the other needs none, or stands tall on a narrow face where the other lies flat. Candidates
// are the six axis directions and, with automatic, what the slicer's own auto-orient picks.
struct PrintOrientation
{
    Matrix3d    rotation = Matrix3d::Identity();
    bool        turned   = false;
    std::string reason; // no_flat_face, needs_supports or tall_and_narrow, when turned
    PrintStance written, chosen;
};

// One part of a design as OpenSCAD built it; part is empty for a design that is one solid.
struct GeneratedPart
{
    std::string  part;
    TriangleMesh mesh;
    // The mesh stands as it is to stand, as a version that is put back does: it is not turned.
    bool as_is = false;
    // The way up, when it was worked out where the mesh was built; otherwise it is worked out on import.
    std::optional<PrintOrientation> way;
};
// A part of the design that is in the project already: its object and the generated volume in it.
struct PlacedPart
{
    std::string part, object_id, volume_id;
};
// The plate in world XY and any fixed obstacles. The edited model supplies the
// object footprints, since a rebuild can resize or remove objects.
struct PlateRoom
{
    BoundingBoxf              plate;
    std::vector<BoundingBoxf> taken;
};

// Only the objects that this build changed or removed are kept for Discard.
// Matching a generated mesh alone cannot protect added volumes, paint or instances.
class GeneratedDiscard
{
public:
    GeneratedDiscard(const Model& before, const nlohmann::json& parts);
    void remember_result(const Model& after);
    std::optional<PreparedModelEdit> prepare(const Model& current) const;

private:
    Model                    m_before;
    std::vector<size_t>      m_positions;
    std::set<std::string>    m_affected;
    std::string              m_expected;
};
// The parts of one design put into the project in one step. A part that is new becomes an object of
// its own at a free place on the plate. A part that is there already is rebuilt in place, keeping its
// transforms, filament and the object's other volumes; its painting no longer matches the mesh and is
// cleared. One whose mesh came out the same is left as it is, painting included, and an object whose
// part is no longer built is removed. Every mesh is turned the way it prints most easily (see
// best_orientation), centred in XY and set with its bottom on the bed. result["parts"] says what
// became of each.
PreparedModelEdit prepare_generated_parts(const Model&                    model,
                                          std::vector<GeneratedPart>      built,
                                          const GenerateModelRequest&     request,
                                          const std::vector<PlacedPart>&  existing,
                                          const std::optional<PlateRoom>& room,
                                          double                          support_angle_deg);
// The same for one solid: a new object at the plate's centre, or the generated part volume_id of
// request.object_id rebuilt in place.
PreparedModelEdit prepare_generated_model(const Model&                model,
                                          TriangleMesh                mesh,
                                          const GenerateModelRequest& request,
                                          const std::string&          volume_id,
                                          const std::optional<Vec3d>& plate_center);

std::uint64_t mesh_fingerprint(const indexed_triangle_set& mesh);

// How the mesh prints standing the way rotation turns it. support_angle_deg is the profile's
// threshold: a face within that many degrees of level needs support.
PrintStance print_stance(const indexed_triangle_set& mesh, const Matrix3d& rotation, double support_angle_deg);

// The way up the mesh prints most easily. The slicer's auto-orient takes two and a half seconds on
// half a million triangles and six on a million, so this belongs off the window's thread; stop, when
// given, is asked while auto-orient runs, and what the axis directions give is returned then.
PrintOrientation best_orientation(const indexed_triangle_set& mesh, double support_angle_deg, bool automatic = true,
                                  const std::function<bool()>& stop = {});

// Places on a plate for new boxes of these XY sizes: each as near the plate's centre as it stands
// clear, by gap, of what is there and of the boxes before it. One that fits nowhere gets the centre
// and clear = false.
struct FreePlace
{
    Vec2d centre = Vec2d::Zero();
    bool  clear  = true;
};
std::vector<FreePlace> free_places(const BoundingBoxf& plate, std::vector<BoundingBoxf> taken, const std::vector<Vec2d>& sizes, double gap = 6.);

// OpenSCAD code of parts made by generate_model. A lookup matches the part's
// current mesh, so undo, redo and manual mesh edits never return code that
// describes different geometry.
class GeneratedModels
{
public:
    struct Source
    {
        std::string name, code;
        // For a part of a design in several parts: its name in the program, the names of all the
        // program's parts, and the number that the objects built from one program share.
        std::string              part;
        std::vector<std::string> parts;
        std::uint64_t            set = 0;
        nlohmann::json           design;
    };
    void          record(const ModelVolume& volume, std::string name, std::string code);
    void          record(const ModelVolume& volume, Source source);
    const Source* find(const ModelVolume& volume) const;
    // A number no set has had yet.
    std::uint64_t new_set() { return ++m_sets; }

private:
    struct Entry
    {
        size_t        volume_id;
        std::uint64_t mesh;
        Source        source;
    };
    std::vector<Entry> m_entries;
    std::uint64_t      m_sets = 0;
};

} // namespace Slic3r::AIPrintAssistant
