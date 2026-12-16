#pragma once

// Helpers shared by the MCP tools. Everything here that touches application state must be called on the
// UI thread (inside run_on_ui).

#include "McpCore.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"

#include <string>
#include <vector>

namespace Slic3r {
class PresetBundle;
namespace GUI {
class Plater;
class PartPlate;
namespace MCP {

Plater &plater();

struct ObjectRef
{
    int          index  = -1;
    ModelObject *object = nullptr;
};

// Finds an object by its stable object_id (as returned by list_objects). Throws ToolError listing valid ids.
ObjectRef find_object(int object_id);
ObjectRef find_object_arg(const json &args, const char *key = "object_id");

// Plate index (0-based) holding the given instance, -1 if it is outside all plates.
int plate_of_instance(int obj_idx, int inst_idx);

json vec3_json(const Vec3d &v, int decimals = 3);
double round_to(double v, int decimals);

// Short facts about an object (no per-volume detail).
json object_summary(int obj_idx);
// Full facts: instances, volumes/modifiers, per-object settings, mesh health.
json object_detail(int obj_idx);
json mesh_health(const TriangleMeshStats &stats);

// Path confinement: resolves `path` (absolute, or relative to the first allowed folder) and checks it lies
// inside one of the folders the user allowed in Preferences. For writes the parent folder is created if it
// is inside an allowed folder; existing files are only replaced when `overwrite` is true.
std::string resolve_allowed_path(const std::string &path, bool for_write, bool overwrite,
                                 const std::vector<std::string> &allowed_extensions);

// Validates a plate argument (0-based); -1 means "current plate".
int resolve_plate(const json &args, const char *key = "plate");

}}} // namespace Slic3r::GUI::MCP
