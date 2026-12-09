#include "profiles.h"
#include "resource_ids.h"

#include <windows.h>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <memory>

namespace {
using nlohmann::json;
constexpr size_t maxProfiles = 128;
constexpr auto allowedModifiers = MOD_CONTROL | MOD_ALT | MOD_SHIFT;

bool existingFile(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

bool writeFile(const std::filesystem::path& path, std::string_view bytes, bool replace)
{
    const auto temp = path.wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId());
    try {
        std::ofstream stream(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        stream.close();
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
        if (MoveFileExW(temp.c_str(), path.c_str(), flags)) return true;
    } catch (...) {}
    DeleteFileW(temp.c_str());
    // Another instance might have generated the file while this one was starting.
    return !replace && existingFile(path);
}

bool writeEmbeddedFile(const std::filesystem::path& path, WORD id)
{
    if (existingFile(path)) return true;
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) return false;
    const auto data = LoadResource(module, resource);
    const auto bytes = SizeofResource(module, resource);
    if (!data || !bytes) return false;
    const auto* content = static_cast<const char*>(LockResource(data));
    return content && writeFile(path, std::string_view(content, bytes), false);
}

bool savePreferences(const std::filesystem::path&, const Preferences&, bool replace);

std::string systemLanguage()
{
    const auto language = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(language) != LANG_CHINESE) return "en";
    const auto region = SUBLANGID(language);
    return region == SUBLANG_CHINESE_TRADITIONAL || region == SUBLANG_CHINESE_HONGKONG ||
           region == SUBLANG_CHINESE_MACAU ? "zh-tw" : "zh-cn";
}

json readJson(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Open preferences");
    return json::parse(stream);
}

template <typename T>
T legacyField(const json& entry, const char* name, T fallback)
{
    const auto field = std::ranges::find_if(entry.items(), [name](const auto& field) {
        return _stricmp(field.key().c_str(), name) == 0;
    });
    if (field == entry.items().end() || field.value().is_null()) return fallback;
    return field.value().template get<T>();
}

Profile readProfile(const json& entry)
{
    Profile profile;
    profile.name = entry.at("name").get<std::string>();
    if (const auto shortcut = entry.find("shortcut"); shortcut != entry.end()) {
        Shortcut candidate;
        if (shortcut->is_number_integer()) {
            const auto digit = shortcut->get<int>();
            if (digit >= 1 && digit <= 9)
                candidate = {MOD_CONTROL | MOD_ALT, static_cast<unsigned>('0' + digit)};
        } else if (shortcut->is_object()) {
            candidate = {shortcut->value("modifiers", 0u), shortcut->value("key", 0u)};
        }
        if (validShortcut(candidate)) profile.shortcut = candidate;
    }
    profile.legacyScaleAll = entry.value("legacyScaleAll", false);
    for (const auto& display : entry.at("displays")) {
        SavedDisplay saved;
        saved.target = {utf16(display.at("device")), utf16(display.at("identity"))};
        saved.mode = {display.at("width"), display.at("height"), display.at("hz")};
        if (auto scale = display.find("scale"); scale != display.end() && !scale->is_null())
            saved.scale = scale->get<int>();
        if (auto desktop = display.find("placement"); desktop != display.end() && desktop->is_object())
            saved.placement = Placement{desktop->at("x"), desktop->at("y"), desktop->at("primary")};
        profile.displays.push_back(std::move(saved));
    }
    if (profile.name.empty() || profile.displays.empty()) throw std::runtime_error("Empty profile");
    return profile;
}

void importLegacy(Preferences& result, const std::filesystem::path& path)
{
    if (!std::filesystem::exists(path)) return;
    for (const auto& entry : readJson(path)) {
        auto name = legacyField(entry, "Name", std::string{});
        if (name.empty()) continue;
        if (result.profiles.size() >= maxProfiles) break;
        const auto device = legacyField(entry, "TargetDisplayDeviceName", std::string{});
        const auto scale = legacyField(entry, "ScalePercent", 0);
        SavedDisplay display{{utf16(device), {}},
            {legacyField(entry, "Width", 0u), legacyField(entry, "Height", 0u), 0},
            scale > 0 ? std::optional{scale} : std::nullopt};
        result.profiles.push_back({std::move(name), {std::move(display)}, {},
                                   legacyField(entry, "ApplyScaleToAllDisplays", false)});
    }
}
}

bool validShortcut(Shortcut shortcut)
{
    if (shortcut.modifiers & ~allowedModifiers) return false;
    const auto key = shortcut.key;
    if (key >= VK_F1 && key <= VK_F11)
        return !(key == VK_F4 && (shortcut.modifiers & MOD_ALT));
    if (!shortcut.modifiers) return false;
    return (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') ||
           (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) || (key >= VK_PRIOR && key <= VK_DOWN) ||
           key == VK_INSERT || key == VK_DELETE || key == VK_SPACE;
}

std::string shortcutText(Shortcut shortcut)
{
    if (!validShortcut(shortcut)) return {};
    std::string text;
    if (shortcut.modifiers & MOD_CONTROL) text += "Ctrl+";
    if (shortcut.modifiers & MOD_ALT) text += "Alt+";
    if (shortcut.modifiers & MOD_SHIFT) text += "Shift+";
    const auto key = shortcut.key;
    if (key >= VK_F1 && key <= VK_F11) return text + "F" + std::to_string(key - VK_F1 + 1);
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return text + "Num " + std::to_string(key - VK_NUMPAD0);
    switch (key) {
    case VK_PRIOR: return text + "Page Up";
    case VK_NEXT: return text + "Page Down";
    case VK_HOME: return text + "Home";
    case VK_END: return text + "End";
    case VK_LEFT: return text + "Left";
    case VK_RIGHT: return text + "Right";
    case VK_UP: return text + "Up";
    case VK_DOWN: return text + "Down";
    case VK_INSERT: return text + "Insert";
    case VK_DELETE: return text + "Delete";
    case VK_SPACE: return text + "Space";
    default: return text + static_cast<char>(key);
    }
}

std::string utf8(const std::wstring& text)
{
    const auto count = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), count, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(bytes), '\0');
    if (bytes) WideCharToMultiByte(CP_UTF8, 0, text.data(), count, result.data(), bytes, nullptr, nullptr);
    return result;
}

std::wstring utf16(const std::string& text)
{
    const auto count = static_cast<int>(text.size());
    const int chars = MultiByteToWideChar(CP_UTF8, 0, text.data(), count, nullptr, 0);
    std::wstring result(static_cast<size_t>(chars), L'\0');
    if (chars) MultiByteToWideChar(CP_UTF8, 0, text.data(), count, result.data(), chars);
    return result;
}

std::filesystem::path programDirectory()
{
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length >= module.size()) return {};
    module.resize(length);
    return std::filesystem::path(module).parent_path();
}

std::filesystem::path preferencesPath()
{
    const auto directory = programDirectory();
    return directory.empty() ? std::filesystem::path{} : directory / L"config" / L"settings.json";
}

bool preparePortableFiles(const std::filesystem::path& directory)
{
    if (directory.empty()) return false;
    const auto lang = directory / L"lang";
    const auto config = directory / L"config";
    std::error_code langError, configError;
    std::filesystem::create_directories(lang, langError);
    std::filesystem::create_directories(config, configError);
    bool ready = !langError && !configError;
    if (!langError) {
        struct ResourceFile { const wchar_t* name; WORD id; };
        constexpr ResourceFile files[]{
            {L"zh-cn.ini", LANG_ZH_CN}, {L"zh-tw.ini", LANG_ZH_TW}, {L"en.ini", LANG_EN},
            {L"README.md", LANG_README}, {L"ThirdPartyNotices.txt", THIRD_PARTY_NOTICES}
        };
        for (const auto& file : files)
            if (!writeEmbeddedFile(lang / file.name, file.id)) ready = false;
    }
    if (!configError) {
        const auto settings = config / L"settings.json";
        if (!existingFile(settings)) {
            std::string error;
            const auto defaults = readPreferences(settings, error);
            if (!error.empty() || !savePreferences(settings, defaults, false)) ready = false;
        }
    }
    return ready;
}

Preferences readPreferences(const std::filesystem::path& path, std::string& error)
{
    Preferences result;
    result.language = systemLanguage();
    try {
        if (path.empty()) throw std::runtime_error("Program directory unavailable");
        if (std::filesystem::exists(path)) {
            const auto data = readJson(path);
            if (data.at("version") != 1) throw std::runtime_error("Unknown preferences version");
            if (const auto lang = data.find("language"); lang != data.end()) {
                if (lang->is_string()) result.language = lang->get<std::string>();
                else if (lang->is_number_integer()) {
                    constexpr const char* ids[]{"zh-cn", "zh-tw", "en"};
                    result.language = ids[std::clamp(lang->get<int>(), 0, 2)];
                }
            }
            if (const auto position = data.find("windowPosition"); position != data.end() && position->is_object())
                result.position = WindowPosition{position->at("x"), position->at("y")};
            result.dark = data.value("dark", false);
            result.closeToTray = data.value("closeToTray", true);
            for (const auto& entry : data.at("profiles")) {
                if (result.profiles.size() >= maxProfiles) break;
                result.profiles.push_back(readProfile(entry));
            }
            if (const auto history = data.find("confirmed"); history != data.end())
                for (const auto& entry : *history) {
                    if (result.confirmed.size() >= 16) break;
                    result.confirmed.push_back(readProfile(entry));
                }
            if (const auto rule = data.find("focusRule"); rule != data.end())
                result.rule = {rule->value("executable", ""), rule->value("apply", ""), rule->value("restore", "")};
        } else {
            importLegacy(result, path.parent_path() / L"profiles.json");
        }
    } catch (...) {
        error = "读取设置或旧版方案失败";
        result.profiles.clear();
        result.confirmed.clear();
        result.rule = {};
    }
    return result;
}

namespace {
bool savePreferences(const std::filesystem::path& path, const Preferences& settings, bool replace)
{
    if (path.empty()) return false;

    try {
        const auto encode = [](const std::vector<Profile>& profiles) {
            json entries = json::array();
            for (const auto& profile : profiles) {
                json displays = json::array();
                for (const auto& display : profile.displays) {
                    displays.push_back({{"device", utf8(display.target.device)}, {"identity", utf8(display.target.identity)},
                        {"width", display.mode.width}, {"height", display.mode.height}, {"hz", display.mode.hz},
                        {"scale", display.scale ? json(*display.scale) : json(nullptr)}});
                    if (display.placement)
                        displays.back()["placement"] = {{"x", display.placement->x}, {"y", display.placement->y},
                                                         {"primary", display.placement->primary}};
                }
                entries.push_back({{"name", profile.name}, {"shortcut", {{"modifiers", profile.shortcut.modifiers}, {"key", profile.shortcut.key}}},
                                  {"legacyScaleAll", profile.legacyScaleAll}, {"displays", displays}});
            }
            return entries;
        };
        json data{{"version", 1}, {"language", settings.language}, {"dark", settings.dark},
            {"closeToTray", settings.closeToTray}, {"profiles", encode(settings.profiles)},
            {"confirmed", encode(settings.confirmed)}, {"focusRule", {{"executable", settings.rule.executable},
                {"apply", settings.rule.apply}, {"restore", settings.rule.restore}}}};
        if (settings.position) data["windowPosition"] = {{"x", settings.position->x}, {"y", settings.position->y}};
        std::filesystem::create_directories(path.parent_path());
        return writeFile(path, data.dump(2) + '\n', replace);
    } catch (...) {
        return false;
    }
}
}

bool writePreferences(const std::filesystem::path& path, const Preferences& settings)
{
    return savePreferences(path, settings, true);
}

std::vector<DisplayChange> resolveProfile(const Profile& profile, const std::vector<Display>& active,
                                          std::string& error)
{
    std::vector<DisplayChange> requests;
    for (const auto& saved : profile.displays) {
        const auto match = [&](const Display& display) {
            if (!saved.target.identity.empty()) return display.target.identity == saved.target.identity;
            return saved.target.device.empty() ? display.primary : display.target.device == saved.target.device;
        };
        const auto found = std::ranges::find_if(active, match);
        if (found == active.end() || std::ranges::count_if(active, match) != 1) {
            error = "方案目标显示器当前不可用";
            return {};
        }
        Mode mode = saved.mode;
        if (mode.hz == 0 && mode.width && mode.height) {
            mode.hz = found->current.hz;
            if (std::ranges::find(found->modes, mode) == found->modes.end()) {
                const auto alternative = std::ranges::find_if(found->modes, [mode](Mode candidate) {
                    return candidate.width == mode.width && candidate.height == mode.height;
                });
                if (alternative != found->modes.end()) mode = *alternative;
            }
        }
        requests.push_back({found->target, mode.width && mode.height ? std::optional{mode} : std::nullopt, saved.scale, saved.placement});
        if (profile.legacyScaleAll && saved.scale) {
            for (const auto& display : active) {
                if (display.target != found->target) requests.push_back({display.target, std::nullopt, saved.scale});
            }
        }
    }
    return requests;
}
