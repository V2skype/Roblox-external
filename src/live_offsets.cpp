#include "live_offsets.hpp"

#include "offsets_roblox.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace {

struct Entry {
    const char* key;
    uintptr_t* variable;
    uintptr_t minimum;  // smallest value a dumped file may carry for this key
    uintptr_t maximum;  // largest sane value; rejects a misparsed line
};

// Key -> compiled variable. RVA keys are module offsets (a few MB), field keys are
// struct offsets (a few KB); the bounds keep a typo from silently pointing at garbage.
const Entry kEntries[] = {
    {"fake_data_model_pointer", &RbxOffsets::FakeDataModelPointer, 0x1000, 0x40000000},
    {"visual_engine_pointer", &RbxOffsets::VisualEnginePointer, 0x1000, 0x40000000},
    {"task_scheduler_pointer", &RbxOffsets::TaskSchedulerPointer, 0x1000, 0x40000000},
    {"fake_data_model_real_data_model", &RbxOffsets::FakeDataModelRealDataModel, 0x8, 0x3000},
    {"visual_engine_fake_data_model", &RbxOffsets::VisualEngineFakeDataModel, 0x8, 0x4000},
    {"data_model_workspace", &RbxOffsets::DataModelWorkspace, 0x8, 0x3000},
    {"data_model_script_context", &RbxOffsets::DataModelScriptContext, 0x8, 0x3000},
    {"data_model_creator_id", &RbxOffsets::DataModelCreatorId, 0x8, 0x600},
    {"data_model_game_id", &RbxOffsets::DataModelGameId, 0x8, 0x600},
    {"data_model_place_id", &RbxOffsets::DataModelPlaceId, 0x8, 0x600},
    {"data_model_place_version", &RbxOffsets::DataModelPlaceVersion, 0x8, 0x600},
    {"workspace_current_camera", &RbxOffsets::WorkspaceCurrentCamera, 0x8, 0x3000},
    {"camera_subject", &RbxOffsets::CameraSubject, 0x8, 0x2000},
    {"camera_type", &RbxOffsets::CameraType, 0x8, 0x2000},
    {"camera_field_of_view", &RbxOffsets::CameraFieldOfView, 0x8, 0x2000},
    {"camera_position", &RbxOffsets::CameraPosition, 0x8, 0x2000},
    {"camera_rotation", &RbxOffsets::CameraRotation, 0x8, 0x2000},
    {"camera_viewport", &RbxOffsets::CameraViewport, 0x8, 0x2000},
    {"camera_viewport_size", &RbxOffsets::CameraViewportSize, 0x8, 0x2000},
    {"mouse_service_mouse_position", &RbxOffsets::MouseServiceMousePosition, 0x8, 0x2000},
    {"mouse_service_input_object", &RbxOffsets::MouseServiceInputObject, 0x8, 0x2000},
    {"mouse_service_input_object2", &RbxOffsets::MouseServiceInputObject2, 0x8, 0x2000},
    {"visual_engine_view_matrix", &RbxOffsets::VisualEngineViewMatrix, 0x0, 0x4000},
    {"visual_engine_dimensions", &RbxOffsets::VisualEngineDimensions, 0x8, 0x4000},
    {"instance_class_descriptor", &RbxOffsets::InstanceClassDescriptor, 0x8, 0x2000},
    {"class_descriptor_name", &RbxOffsets::ClassDescriptorName, 0x8, 0x2000},
    {"class_descriptor_base", &RbxOffsets::ClassDescriptorBase, 0x8, 0x2000},
    {"class_descriptor_property_list", &RbxOffsets::ClassDescriptorPropertyList, 0x8, 0x2000},
    {"class_descriptor_property_count", &RbxOffsets::ClassDescriptorPropertyCount, 0x8, 0x2000},
    {"instance_name_container", &RbxOffsets::InstanceNameContainer, 0x8, 0x2000},
    {"instance_parent", &RbxOffsets::InstanceParent, 0x8, 0x2000},
    {"instance_children_start", &RbxOffsets::InstanceChildrenStart, 0x8, 0x2000},
    {"child_slot_stride", &RbxOffsets::ChildSlotStride, 0x8, 0x100},
    {"child_slot_object", &RbxOffsets::ChildSlotObject, 0x0, 0x100},
    {"std_string_size", &RbxOffsets::StdStringSize, 0x8, 0x40},
    {"std_string_capacity", &RbxOffsets::StdStringCapacity, 0x8, 0x40},
    {"humanoid_health", &RbxOffsets::HumanoidHealth, 0x8, 0x2000},
    {"humanoid_max_health", &RbxOffsets::HumanoidMaxHealth, 0x8, 0x2000},
    {"humanoid_walk_speed", &RbxOffsets::HumanoidWalkSpeed, 0x8, 0x2000},
    {"humanoid_jump_power", &RbxOffsets::HumanoidJumpPower, 0x8, 0x2000},
    {"humanoid_platform_stand", &RbxOffsets::HumanoidPlatformStand, 0x8, 0x2000},
    {"humanoid_evaluate_state_machine", &RbxOffsets::HumanoidEvaluateStateMachine, 0x8, 0x2000},
    {"humanoid_move_direction", &RbxOffsets::HumanoidMoveDirection, 0x8, 0x2000},
    {"humanoid_root_part", &RbxOffsets::HumanoidRootPart, 0x8, 0x2000},
    {"humanoid_walk_speed_check", &RbxOffsets::HumanoidWalkSpeedCheck, 0x8, 0x2000},
    {"humanoid_hip_height", &RbxOffsets::HumanoidHipHeight, 0x8, 0x2000},
    {"humanoid_jump_height", &RbxOffsets::HumanoidJumpHeight, 0x8, 0x2000},
    {"humanoid_use_jump_power", &RbxOffsets::HumanoidUseJumpPower, 0x8, 0x2000},
    {"humanoid_jump", &RbxOffsets::HumanoidJump, 0x8, 0x2000},
    {"humanoid_walk_direction", &RbxOffsets::HumanoidWalkDirection, 0x8, 0x2000},
    {"humanoid_target_point", &RbxOffsets::HumanoidTargetPoint, 0x8, 0x2000},
    {"workspace_world", &RbxOffsets::WorkspaceWorld, 0x8, 0x2000},
    {"world_primitives", &RbxOffsets::WorldPrimitives, 0x8, 0x2000},
    {"primitive_size", &RbxOffsets::PrimitiveSize, 0x8, 0x2000},
    {"primitive_owner", &RbxOffsets::PrimitiveOwner, 0x8, 0x2000},
    {"primitive_position", &RbxOffsets::PrimitivePosition, 0x8, 0x2000},
    {"primitive_rotation", &RbxOffsets::PrimitiveRotation, 0x8, 0x2000},
    {"primitive_velocity", &RbxOffsets::PrimitiveVelocity, 0x8, 0x2000},
    {"primitive_angular_velocity", &RbxOffsets::PrimitiveAngularVelocity, 0x8, 0x2000},
    {"primitive_assembly", &RbxOffsets::PrimitiveAssembly, 0x8, 0x2000},
    {"base_part_primitive", &RbxOffsets::BasePartPrimitive, 0x8, 0x2000},
    {"primitive_flags", &RbxOffsets::PrimitiveFlags, 0x0, 0x800},
    {"lighting_clock_time", &RbxOffsets::LightingClockTime, 0x0, 0x1000},
    {"lighting_ambient", &RbxOffsets::LightingAmbient, 0x0, 0x1000},
    {"lighting_outdoor_ambient", &RbxOffsets::LightingOutdoorAmbient, 0x0, 0x1000},
    {"lighting_brightness", &RbxOffsets::LightingBrightness, 0x0, 0x1000},
    {"lighting_fog_start", &RbxOffsets::LightingFogStart, 0x0, 0x1000},
    {"lighting_fog_end", &RbxOffsets::LightingFogEnd, 0x0, 0x1000},
    {"lighting_fog_color", &RbxOffsets::LightingFogColor, 0x0, 0x1000},
    {"base_part_transparency", &RbxOffsets::BasePartTransparency, 0x8, 0x2000},
    {"base_part_local_transparency", &RbxOffsets::BasePartLocalTransparency, 0x8, 0x2000},
    {"workspace_gravity_direction", &RbxOffsets::WorkspaceGravityDirection, 0x8, 0x2000},
    {"players_local_player", &RbxOffsets::PlayersLocalPlayer, 0x8, 0x2000},
    {"player_model_instance", &RbxOffsets::PlayerModelInstance, 0x8, 0x2000},
    {"player_team", &RbxOffsets::PlayerTeam, 0x8, 0x2000},
    {"player_team_color", &RbxOffsets::PlayerTeamColor, 0x8, 0x2000},
    {"player_camera_field_of_view", &RbxOffsets::PlayerCameraFieldOfView, 0x8, 0x2000},
    {"body_colors_first_color", &RbxOffsets::BodyColorsFirstColor, 0x0, 0x1000},
    {"body_color_record_stride", &RbxOffsets::BodyColorRecordStride, 0x8, 0x100},
};

std::string StatusText = "compiled table";
bool IsActive = false;
std::string AttemptedBuild;  // build whose ini we last tried, so a replaced client retries

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                            out.data(), size, nullptr, nullptr);
    }
    return out;
}

std::wstring ExeDirectory() {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return {};
    std::wstring file(path, length);
    const std::size_t slash = file.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return file.substr(0, slash + 1);
}

std::string Trim(std::string text) {
    const auto notSpace = [](unsigned char c) { return std::isspace(c) == 0; };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
    text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
    return text;
}

std::string Lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ParseUnsigned(const std::string& text, uintptr_t& value) {
    if (text.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 0);
    if (errno != 0 || end == text.c_str()) return false;
    while (end != nullptr && *end != '\0' && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (end == nullptr || *end != '\0') return false;
    value = static_cast<uintptr_t>(parsed);
    return true;
}

}  // namespace

namespace LiveOffsets {

bool LoadFrom(const std::wstring& path, const std::string& runningBuildId, std::string& detail) {
    std::ifstream file(path);
    if (!file) {
        detail = "offsets.live.ini not found";
        return false;
    }

    // Parse everything first; only a complete, matching, in-range file is applied.
    std::unordered_map<std::string, uintptr_t> values;
    std::string build;
    std::vector<std::string> rejected;
    std::string line;
    int lineNumber = 0;
    while (std::getline(file, line)) {
        ++lineNumber;
        if (lineNumber == 1 && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) {
            line.erase(0, 3);  // UTF-8 BOM
        }
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) line.resize(comment);
        line = Trim(line);
        if (line.empty()) continue;
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            rejected.push_back("line " + std::to_string(lineNumber) + " has no '='");
            continue;
        }
        const std::string key = Lower(Trim(line.substr(0, equals)));
        const std::string text = Trim(line.substr(equals + 1));
        if (key == "build") {
            build = text;
            continue;
        }
        uintptr_t value = 0;
        if (!ParseUnsigned(text, value)) {
            rejected.push_back("line " + std::to_string(lineNumber) + ": bad number for " + key);
            continue;
        }
        values[key] = value;
    }

    if (build.empty()) {
        detail = "offsets.live.ini has no build= line";
        return false;
    }
    if (Lower(build) != Lower(runningBuildId)) {
        detail = "offsets.live.ini is for " + build + ", client is " + runningBuildId;
        return false;
    }

    // Validate against the table before touching anything.
    std::vector<std::pair<const Entry*, uintptr_t>> accepted;    accepted.reserve(std::size(values));
    for (const Entry& entry : kEntries) {
        const auto found = values.find(entry.key);
        if (found == values.end()) continue;
        const uintptr_t value = found->second;
        if (value < entry.minimum || value > entry.maximum) {
            rejected.push_back(std::string(entry.key) + " = " +
                               std::to_string(value) + " is outside the sane range");
            continue;
        }
        accepted.emplace_back(&entry, value);
    }

    if (accepted.empty()) {
        detail = "offsets.live.ini matched the build but carried no usable keys";
        return false;
    }

    // Fail closed: a table with one bad line is not applied at all. Applying the rest
    // would mix two builds' layouts, which is how a write lands in the wrong field.
    if (!rejected.empty()) {
        detail = "offsets.live.ini rejected: " + rejected.front();
        if (rejected.size() > 1) detail += " (+" + std::to_string(rejected.size() - 1) + " more)";
        return false;
    }

    for (const auto& [entry, value] : accepted) {
        *entry->variable = value;
    }

    RbxOffsets::kActiveBuild = build;
    RbxOffsets::kTableSource = "offsets.live.ini";
    IsActive = true;
    StatusText = "offsets.live.ini (" + build + ", " + std::to_string(accepted.size()) + " keys)";
    detail = StatusText;
    return true;
}

bool EnsureLoaded(const std::string& runningBuildId) {
    if (runningBuildId.empty()) {
        StatusText = "compiled table (client build not running yet)";
        return IsActive;
    }
    if (runningBuildId == AttemptedBuild) return IsActive;
    AttemptedBuild = runningBuildId;

    if (runningBuildId == RbxOffsets::kBuild) {
        StatusText = "compiled table (" + runningBuildId + ")";
        return IsActive;
    }

    const std::wstring directory = ExeDirectory();
    if (directory.empty()) {
        StatusText = "compiled table (executable path unknown)";
        return false;
    }
    std::string detail;
    if (LoadFrom(directory + L"offsets.live.ini", runningBuildId, detail)) {
        StatusText = detail;
        return true;
    }
    StatusText = "compiled table (" + detail + ")";
    return false;
}

const std::string& Status() { return StatusText; }

bool Active() { return IsActive; }

}  // namespace LiveOffsets
