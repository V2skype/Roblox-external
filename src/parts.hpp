#pragma once

#include "game.hpp"

#include <cmath>
#include <initializer_list>
#include <string>

// Canonical aim/trigger body-part indexing, shared by the aimbot, the triggerbot and the ESP so a
// "head" means the same point in all three. Index order is what `aim_target_part` and
// `trigger_target_part` store:
//   0 head, 1 torso, 2 humanoid root, 3 left arm, 4 right arm, 5 left leg, 6 right leg,
//   7 head-or-torso (first that resolves), 8 head (callers that want every part iterate bones).
// Bones come from the Players-service scan and carry R6 and R15 names; when a bone is missing the
// point falls back to the measured box, which always exists.
namespace parts {

inline const Bone* FindBone(const Entity& entity, std::initializer_list<const char*> names) {
    for (const char* name : names) {
        for (const Bone& bone : entity.bones) {
            if (bone.name == name) return &bone;
        }
    }
    return nullptr;
}

inline bool Finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// Head point: the top of the measured box when no bone is known, because that is where the head
// sits on every rig and it survives the primitive-only fallback path.
inline Vec3 HeadPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"Head"})) {
        if (Finite(bone->position)) return bone->position;
    }
    Vec3 point = entity.center;
    point.y += entity.halfExtent.y * 0.72f;
    return point;
}

inline Vec3 TorsoPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"UpperTorso", "Torso", "LowerTorso"})) {
        if (Finite(bone->position)) return bone->position;
    }
    return entity.center;
}

inline Vec3 RootPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"HumanoidRootPart", "RootPart"})) {
        if (Finite(bone->position)) return bone->position;
    }
    if (Finite(entity.rootPosition)) return entity.rootPosition;
    return entity.center;
}

inline Vec3 LeftArmPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"LeftUpperArm", "Left Arm", "LeftArm", "LeftLowerArm"})) {
        if (Finite(bone->position)) return bone->position;
    }
    Vec3 point = entity.center;
    point.x -= entity.halfExtent.x * 0.8f;
    point.y += entity.halfExtent.y * 0.25f;
    return point;
}

inline Vec3 RightArmPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"RightUpperArm", "Right Arm", "RightArm", "RightLowerArm"})) {
        if (Finite(bone->position)) return bone->position;
    }
    Vec3 point = entity.center;
    point.x += entity.halfExtent.x * 0.8f;
    point.y += entity.halfExtent.y * 0.25f;
    return point;
}

inline Vec3 LeftLegPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"LeftUpperLeg", "Left Leg", "LeftLeg", "LeftLowerLeg"})) {
        if (Finite(bone->position)) return bone->position;
    }
    Vec3 point = entity.center;
    point.x -= entity.halfExtent.x * 0.4f;
    point.y -= entity.halfExtent.y * 0.6f;
    return point;
}

inline Vec3 RightLegPoint(const Entity& entity) {
    if (const Bone* bone = FindBone(entity, {"RightUpperLeg", "Right Leg", "RightLeg", "RightLowerLeg"})) {
        if (Finite(bone->position)) return bone->position;
    }
    Vec3 point = entity.center;
    point.x += entity.halfExtent.x * 0.4f;
    point.y -= entity.halfExtent.y * 0.6f;
    return point;
}

// Single point for one part index. Index 8 resolves to the head; a caller that wants "every limb"
// iterates the list from AllParts instead.
inline Vec3 PointFor(const Entity& entity, int part) {
    switch (part) {
        case 1: return TorsoPoint(entity);
        case 2: return RootPoint(entity);
        case 3: return LeftArmPoint(entity);
        case 4: return RightArmPoint(entity);
        case 5: return LeftLegPoint(entity);
        case 6: return RightLegPoint(entity);
        case 7: {
            // Head when the rig has one, torso otherwise: the safest single point on an unknown rig.
            if (FindBone(entity, {"Head"}) != nullptr) return HeadPoint(entity);
            return TorsoPoint(entity);
        }
        case 8: return HeadPoint(entity);
        default: return HeadPoint(entity);
    }
}

// Every point a caller should try for the "all parts" modes.
inline std::initializer_list<int> AllPartIndices() { return {0, 1, 2, 3, 4, 5, 6}; }

}  // namespace parts
