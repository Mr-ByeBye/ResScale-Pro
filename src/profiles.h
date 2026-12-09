#pragma once

#include "display.h"
#include <filesystem>

struct WindowPosition { int x{}, y{}; };

struct SavedDisplay {
    Target target;
    Mode mode;
    std::optional<int> scale;
    std::optional<Placement> placement;
};

struct Shortcut {
    unsigned modifiers{};
    unsigned key{};
    explicit operator bool() const { return key != 0; }
    bool operator==(const Shortcut&) const = default;
};

bool validShortcut(Shortcut);
std::string shortcutText(Shortcut);

struct Profile {
    std::string name;
    std::vector<SavedDisplay> displays;
    Shortcut shortcut;
    bool legacyScaleAll{};
};

struct FocusRule {
    std::string executable;
    std::string apply;
    std::string restore;
};

struct Preferences {
    std::string language{"zh-cn"};
    std::optional<WindowPosition> position;
    bool dark{};
    bool closeToTray{true};
    std::vector<Profile> profiles;
    std::vector<Profile> confirmed;
    FocusRule rule;
};

std::string utf8(const std::wstring&);
std::wstring utf16(const std::string&);
std::filesystem::path programDirectory();
std::filesystem::path preferencesPath();
// Populate the executable's data directories without changing existing files.
bool preparePortableFiles(const std::filesystem::path& directory);
Preferences readPreferences(const std::filesystem::path&, std::string& error);
bool writePreferences(const std::filesystem::path&, const Preferences&);
std::vector<DisplayChange> resolveProfile(const Profile&, const std::vector<Display>&, std::string& error);
