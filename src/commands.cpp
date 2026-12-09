#include "commands.h"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <charconv>
#include <memory>

namespace {
std::optional<unsigned> number(std::string_view value)
{
    unsigned result{};
    const auto end = value.data() + value.size();
    const auto [next, error] = std::from_chars(value.data(), end, result);
    if (error != std::errc{} || next != end || !result) return std::nullopt;
    return result;
}

bool matches(const SavedDisplay& saved, const DisplayChange& request)
{
    return !saved.target.identity.empty() && saved.target.identity == request.target.identity &&
           (!request.mode || saved.mode == *request.mode) &&
           (!request.scale || saved.scale == request.scale) &&
           (!request.placement || saved.placement == request.placement);
}

bool covers(const Profile& profile, const std::vector<DisplayChange>& requests)
{
    return std::ranges::all_of(requests, [&](const auto& request) {
        return std::ranges::any_of(profile.displays, [&](const auto& display) { return matches(display, request); });
    });
}
}

void rememberDisplays(Preferences& settings, const std::vector<Display>& displays)
{
    Profile snapshot{"confirmed", {}, {}, false};
    for (const auto& display : displays) {
        if (!display.target.identity.empty())
            snapshot.displays.push_back({display.target, display.current, display.scale, display.placement});
    }
    if (snapshot.displays.empty()) return;
    std::vector<DisplayChange> requests;
    for (const auto& display : snapshot.displays)
        requests.push_back({display.target, display.mode, display.scale, display.placement});
    auto& history = settings.confirmed;
    std::erase_if(history, [&](const auto& entry) {
        return entry.displays.size() == snapshot.displays.size() && covers(entry, requests);
    });
    history.insert(history.begin(), std::move(snapshot));
    if (history.size() > 16) history.resize(16);
}

const Profile* findProfile(const Preferences& settings, const std::string& name)
{
    const auto wide = utf16(name);
    const auto match = std::ranges::find_if(settings.profiles, [&](const Profile& candidate) {
        return CompareStringOrdinal(wide.c_str(), -1, utf16(candidate.name).c_str(), -1, TRUE) == CSTR_EQUAL;
    });
    return match == settings.profiles.end() ? nullptr : &*match;
}

bool mayApplySilently(const std::vector<Display>& displays, const Preferences& settings,
                      const std::vector<DisplayChange>& requests)
{
    Profile current{"current", {}, {}, false};
    for (const auto& display : displays)
        current.displays.push_back({display.target, display.current, display.scale, display.placement});
    return covers(current, requests) || std::ranges::any_of(settings.confirmed, [&](const Profile& saved) {
        return covers(saved, requests);
    });
}

CommandResult runSilent(DisplayBackend& backend, DisplayTrial& trial, const Preferences& settings,
                        const std::vector<DisplayChange>& requests, std::string& status)
{
    if (trial.pending()) {
        status = "请先确认或恢复上一次切换";
        return CommandResult::Failed;
    }
    if (!mayApplySilently(backend.read(), settings, requests)) {
        status = "静默切换仅支持已确认的显示配置";
        return CommandResult::Unconfirmed;
    }
    status = trial.start(requests, DisplayTrial::Clock::now());
    if (status.empty() && trial.pending()) status = trial.keep(DisplayTrial::Clock::now());
    if (!status.empty()) return CommandResult::Failed;
    status = "新显示设置已保留";
    return CommandResult::Success;
}

CommandResult runCommandLine(DisplayBackend& backend, DisplayTrial& trial, const Preferences& settings,
                            const wchar_t* command, std::string& status)
{
    int count{};
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> args(CommandLineToArgvW(command, &count), &LocalFree);
    if (!args || count < 3) return CommandResult::Usage;
    auto* argv = args.get();
    const std::wstring_view first(argv[1]);
    const auto active = backend.read();
    if (first == L"--apply" && count == 3) {
        const auto* profile = findProfile(settings, utf8(argv[2]));
        if (!profile) return CommandResult::Missing;
        auto requests = resolveProfile(*profile, active, status);
        if (!status.empty()) return CommandResult::Missing;
        return runSilent(backend, trial, settings, requests, status);
    }
    if (count % 2 == 0) return CommandResult::Usage;
    std::optional<unsigned> display, hz, scale;
    std::optional<Mode> mode;
    for (int i = 1; i < count; i += 2) {
        const std::wstring_view option(argv[i]);
        const auto value = utf8(argv[i + 1]);
        if (option == L"--display" && !display) {
            display = number(value);
            if (!display) return CommandResult::Usage;
        } else if (option == L"--scale" && !scale) {
            scale = number(value);
            if (!scale || *scale > 500) return CommandResult::Usage;
        } else if (option == L"--hz" && !hz) {
            hz = number(value);
            if (!hz) return CommandResult::Usage;
        } else if (option == L"--res" && !mode) {
            const auto split = value.find_first_of("xX");
            if (split == std::string::npos) return CommandResult::Usage;
            const auto width = number(std::string_view(value).substr(0, split));
            const auto height = number(std::string_view(value).substr(split + 1));
            if (!width || !height) return CommandResult::Usage;
            mode = Mode{*width, *height, 0};
        } else {
            return CommandResult::Usage;
        }
    }
    if (!display || (!mode && !hz && !scale)) return CommandResult::Usage;
    if (*display > active.size()) return CommandResult::Missing;
    const auto& target = active[*display - 1];
    if (mode || hz) {
        mode = mode.value_or(target.current);
        mode->hz = hz.value_or(target.current.hz);
    }
    return runSilent(backend, trial, settings,
                     {{target.target, mode, scale ? std::optional{static_cast<int>(*scale)} : std::nullopt}}, status);
}
