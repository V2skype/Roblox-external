#pragma once

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

struct IllFriends;

// Persistent name list stored next to the exe in friends.ini. Aim, triggerbot and ESP each read it
// through IsFriend when their own "ignore friends" switch is on; the player list UI edits it.
// Names are compared case-insensitively because Roblox display names are not stable in case.
//
// The list itself lives in the Rust core (core/src/store.rs); this class owns the handle and keeps
// a mirror of the names for the UI.
class Friends {
public:
    Friends() = default;
    ~Friends();
    Friends(const Friends&) = delete;
    Friends& operator=(const Friends&) = delete;

    void Load();
    void Save() const;

    bool IsFriend(const std::string& name) const;
    void Add(const std::string& name);
    void Remove(const std::string& name);
    bool Toggle(const std::string& name);

    const std::vector<std::string>& Names() const { return m_names; }

    static std::filesystem::path Path();

private:
    void Refresh();

    IllFriends* m_store = nullptr;
    std::vector<std::string> m_names;
};
