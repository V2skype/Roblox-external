#include "friends.hpp"

#include <windows.h>

#include "illuminati_core.h"

namespace {

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size,
                        nullptr, nullptr);
    return out;
}

}  // namespace

std::filesystem::path Friends::Path() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::filesystem::path exe(buffer, buffer + length);
    return exe.parent_path() / L"friends.ini";
}

Friends::~Friends() { ill_friends_free(m_store); }

// The Rust core owns the list: parsing, the case-insensitive comparison and the 512-entry cap are
// all in core/src/store.rs. `m_names` is a copy kept only so the player list UI can iterate
// without crossing the ABI per row.
void Friends::Refresh() {
    m_names.clear();
    const int count = ill_friends_count(m_store);
    for (int index = 0; index < count; ++index) {
        char buffer[128]{};
        if (ill_friends_name_at(m_store, index, buffer, static_cast<int>(sizeof(buffer))) < 0) continue;
        m_names.emplace_back(buffer);
    }
}

void Friends::Load() {
    ill_friends_free(m_store);
    m_store = ill_friends_load(Narrow(Path().wstring()).c_str());
    if (m_store == nullptr) m_store = ill_friends_new();  // unusable path: keep an empty list
    Refresh();
}

void Friends::Save() const {
    if (m_store == nullptr) return;
    ill_friends_save(m_store, Narrow(Path().wstring()).c_str());
}

bool Friends::IsFriend(const std::string& name) const {
    if (m_store == nullptr) return false;
    return ill_friends_contains(m_store, name.c_str()) != 0;
}

void Friends::Add(const std::string& name) {
    if (m_store == nullptr) return;
    if (ill_friends_add(m_store, name.c_str()) == 0) return;  // blank, duplicate or full
    Save();
    Refresh();
}

void Friends::Remove(const std::string& name) {
    if (m_store == nullptr) return;
    if (ill_friends_remove(m_store, name.c_str()) == 0) return;
    Save();
    Refresh();
}

bool Friends::Toggle(const std::string& name) {
    if (IsFriend(name)) {
        Remove(name);
        return false;
    }
    Add(name);
    return true;
}
