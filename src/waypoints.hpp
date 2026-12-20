#pragma once

#include "config.hpp"
#include "game.hpp"

#include <cstddef>
#include <string>
#include <vector>

struct IllWaypoints;
struct ImDrawList;

// Saved world positions drawn as markers on the overlay. Stored in waypoints.ini next to the exe as
// "name|x|y|z". No teleport: a teleport needs a CFrame write on a root part whose layout this build
// does not expose, so the module only ever draws and edits the list.
//
// The list is owned by the Rust core (core/src/store.rs); this class owns the handle and keeps a
// mirror for drawing and the list panel.
class Waypoints {
public:
    Waypoints() = default;
    ~Waypoints();
    Waypoints(const Waypoints&) = delete;
    Waypoints& operator=(const Waypoints&) = delete;

    void Load();
    void Save() const;

    void AddFromLocal(const Game& game, const std::string& name);
    void Remove(std::size_t index);
    void Clear();

    void Draw(ImDrawList* draw, const Game& game, float width, float height);
    void DrawList(const Game& game, Config& config, bool& changed);
    // Advances a Tween-goto interpolation; call once per frame while writes are allowed.
    void Tick(const Game& game, const Config& config, double now, bool writesAllowed);

    struct Point {
        std::string name;
        Vec3 position;
    };
    const std::vector<Point>& Points() const { return m_points; }

private:
    void Refresh();

    void RequestGoto(const Game& game, const Config& config, const Vec3& target, double now);

    IllWaypoints* m_store = nullptr;
    std::vector<Point> m_points;
    char m_newName[48] = "";
    char m_search[48] = "";
    int m_selected = -1;
    bool m_tweenActive = false;
    Vec3 m_tweenFrom{};
    Vec3 m_tweenTo{};
    double m_tweenStart = 0.0;
    double m_tweenDuration = 0.0;
    float m_tweenSpeed = 200.0f;
};
