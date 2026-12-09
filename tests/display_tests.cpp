#include "windows_display.h"
#include "commands.h"
#include "strings.h"
#include "recovery.h"
#include <windows.h>
#include <fstream>

#include <algorithm>
#include <iostream>
#include <thread>
#include <stdexcept>
#include <string_view>

namespace {
const Mode original{1920, 1080, 60};
const Mode replacement{2560, 1440, 144};
const Target first{L"first", L"monitor-A"};
const Target second{L"second", L"monitor-B"};

class FakeDisplay final : public DisplayBackend {
public:
    std::vector<Display> displays{
        {first, L"A", true, original, {original, replacement}, 100, {100, 150}, {0, 0, true}},
        {second, L"B", false, original, {original, replacement}, 100, {100, 150}, {1920, 0, false}}
    };
    bool rejectSecond{}, rejectTest{}, incorrectReadback{};
    int writes{};
    std::filesystem::path recoveryMarker;

    std::vector<Display> read() override { return displays; }
    std::string testMode(const Target& target, Mode) override
    {
        return target == second && rejectTest ? "mode test failed" : "";
    }
    std::string setMode(const Target& target, Mode mode) override
    {
        ++writes;
        if (target == second && rejectSecond && mode == replacement) return "write failed";
        if (!(incorrectReadback && mode == replacement)) at(target).current = mode;
        if (!recoveryMarker.empty() && mode == original)
            std::ofstream(recoveryMarker, std::ios::binary) << "original mode restored";
        return {};
    }
    std::string setScale(const Target& target, int scale) override
    {
        ++writes;
        at(target).scale = scale;
        return {};
    }
    std::string setLayout(const std::vector<DisplayChange>& changes, LayoutAction action) override
    {
        if (action != LayoutAction::Validate)
            for (const auto& entry : changes) at(entry.target).placement = *entry.placement;
        return {};
    }

    Display& at(const Target& target)
    {
        return *std::ranges::find(displays, target, &Display::target);
    }
};

void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

const std::vector<DisplayChange> changes{{first, replacement, 150}, {second, replacement, 150}};

void runTests()
{
    const auto now = DisplayTrial::Clock::now();
    {
        class UnavailableRecovery final : public DisplayRecovery {
        public:
            bool arm(const std::vector<DisplayChange>&) override { return false; }
            void disarm() override {}
        } recovery;
        FakeDisplay backend;
        DisplayTrial trial(backend, &recovery);
        require(!trial.start(changes, now).empty() && backend.writes == 0 && !trial.pending(),
                "a failed watchdog startup must prevent all display writes");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        require(trial.start(changes, now).empty() && trial.pending(), "valid trial must start");
        require(backend.at(first).current == replacement && backend.at(second).scale == 150,
                "trial must apply both settings");
        require(!trial.start(changes, now).empty(), "must reject overlapping trials");
        require(!trial.tick(trial.deadline() - std::chrono::milliseconds(1)), "must wait until deadline");
        require(trial.tick(trial.deadline()).has_value() && !trial.pending(), "must revert at deadline");
        require(backend.at(first).current == original && backend.at(second).scale == 100, "expiry must restore both displays without persisting");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        backend.rejectSecond = true;
        require(!trial.start(changes, now).empty() && !trial.pending(), "write failure must abort trial");
        require(backend.at(first).current == original && backend.at(first).scale == 100,
                "second-display failure must restore first display");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        backend.rejectTest = true;
        require(!trial.start(changes, now).empty() && backend.writes == 0,
                "all modes must preflight before any write");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        backend.incorrectReadback = true;
        require(!trial.start(changes, now).empty() && !trial.pending() && backend.at(first).scale == 100,
                "readback mismatch must restore the original state");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        require(trial.start(changes, now).empty(), "keep case must start");
        require(trial.keep(trial.deadline() - std::chrono::seconds(1)).empty(), "valid confirmation must persist");
        require(!trial.pending() && backend.at(first).current == replacement,
                "confirmation must retain new settings");
    }
    {
        FakeDisplay backend;
        DisplayTrial trial(backend);
        require(trial.start({{first, original, 100}}, now).empty() && !trial.pending() && backend.writes == 0,
                "identical settings must be a no-op");
    }
}

void testProfiles()
{
    FakeDisplay backend;
    DisplayTrial trial(backend);
    const auto now = DisplayTrial::Clock::now();
    const std::vector<DisplayChange> swap{{first, original, 100, Placement{1920, 0, false}},
                                          {second, original, 100, Placement{0, 0, true}}};
    require(trial.start(swap, now).empty() && trial.pending() && backend.at(second).placement.primary,
            "layout-only trial must change primary");
    require(trial.tick(trial.deadline()).has_value() && backend.at(first).placement.primary,
            "expiry must restore the original layout");
    require(!trial.start({swap.front()}, now).empty(), "layout must include every active display");

    const auto root = std::filesystem::temp_directory_path() /
        (L"ResScalePro-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const auto settingsPath = root / L"config" / L"settings.json";
    const auto legacyPath = root / L"config" / L"profiles.json";
    const auto customLanguage = root / L"lang" / L"qa.ini";
    struct TestFiles {
        std::filesystem::path settings, legacy, language, directory;
        ~TestFiles()
        {
            std::error_code ignored;
            std::filesystem::remove(settings, ignored);
            std::filesystem::remove(legacy, ignored);
            std::filesystem::remove(language, ignored);
            std::filesystem::remove(language.parent_path(), ignored);
            std::filesystem::remove(settings.parent_path(), ignored);
            std::filesystem::remove(legacy.parent_path(), ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{settingsPath, legacyPath, customLanguage, root};
    std::filesystem::create_directories(legacyPath.parent_path());
    std::ofstream(legacyPath, std::ios::binary) <<
        R"([{"name":"Legacy","width":1920,"height":1080,"ScalePercent":100,"TargetDisplayDeviceName":null}])";
    std::string error;
    auto settings = readPreferences(settingsPath, error);
    require(error.empty() && settings.profiles.size() == 1, "must import a legacy profile with null device");
    auto legacy = resolveProfile(settings.profiles.front(), backend.read(), error);
    require(error.empty() && legacy.size() == 1 && legacy.front().target == first &&
            legacy.front().mode == original, "legacy profile must resolve to current mode and primary display");
    settings.language = "zh-tw";
    settings.dark = true;
    settings.position = WindowPosition{120, 340};
    settings.profiles.push_back({"双屏", {{first, original, 100, Placement{0, 0, true}},
                                           {second, original, 100, Placement{1920, 0, false}}}, {MOD_CONTROL | MOD_SHIFT, VK_F9}, false});
    settings.rule = {"test.exe", "Legacy", "双屏"};
    rememberDisplays(settings, backend.read());
    require(writePreferences(settingsPath, settings), "settings must save atomically");
    const auto loaded = readPreferences(settingsPath, error);
    require(error.empty() && loaded.dark && loaded.language == "zh-tw" && loaded.profiles.size() == 2 &&
        loaded.position && loaded.position->x == 120 && loaded.position->y == 340 &&
        loaded.profiles.back().shortcut == Shortcut{MOD_CONTROL | MOD_SHIFT, VK_F9} && loaded.profiles.back().displays[1].placement == Placement{1920, 0, false}
        && loaded.rule.restore == "双屏" && loaded.confirmed.size() == 1, "settings round trip must preserve fields");

    std::ofstream(settingsPath, std::ios::binary | std::ios::trunc) <<
        R"({"version":1,"profiles":[{"name":"Old hotkey","shortcut":2,"displays":[{"device":"first","identity":"monitor-A","width":1920,"height":1080,"hz":60}]}]})";
    const auto prior = readPreferences(settingsPath, error);
    require(error.empty() && prior.profiles.size() == 1, "must load the pre-existing shortcut schema");
    const auto priorShortcut = prior.profiles.front().shortcut;
    require(error.empty() && priorShortcut == Shortcut{MOD_CONTROL | MOD_ALT, '2'} &&
            shortcutText(priorShortcut) == "Ctrl+Alt+2", "legacy numeric shortcut must migrate");
    require(shortcutText({MOD_CONTROL | MOD_SHIFT, VK_F9}) == "Ctrl+Shift+F9" &&
            validShortcut({0, VK_F6}) && !validShortcut({0, 'A'}) &&
            !validShortcut({MOD_ALT, VK_F4}) && !validShortcut({MOD_CONTROL, VK_F12}),
            "custom shortcuts must preserve valid chords and reject reserved or bare typing keys");

    std::filesystem::create_directories(customLanguage.parent_path());
    std::ofstream(customLanguage, std::ios::binary) <<
        "name=Test language\n语言=Language test\n恢复倒计时=Wait {n} sec\nstatus.方案已保存=Saved\n";
    loadLanguages(customLanguage.parent_path());
    require(std::string_view(translate("qa", "语言")) == "Language test" &&
            std::string_view(translate("qa", "未知条目")) == "未知条目" &&
            translateStatus("qa", "方案已保存") == "Saved" &&
            formatCount("qa", "恢复倒计时", "{n} 秒", 7) == "Wait 7 sec",
            "external language files must load and fall back safely");

    auto current = runCommandLine(backend, trial, loaded, L"ResScale.exe --display 1 --res 1920x1080 --scale 100", error);
    require(current == CommandResult::Success && backend.writes == 0, "current mode should succeed without writes");
    error.clear();
    auto bad = runCommandLine(backend, trial, loaded, L"ResScale.exe --display 1 --hz 0", error);
    require(bad == CommandResult::Usage, "invalid arguments must be rejected");
    auto unconfirmed = runSilent(backend, trial, loaded, changes, error);
    require(unconfirmed == CommandResult::Unconfirmed && backend.writes == 0,
            "silent request must reject an unconfirmed mode");
}

bool waitForFile(const std::filesystem::path& path, std::chrono::milliseconds limit)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    do {
        if (std::filesystem::exists(path)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

int recoveryParent(bool commit)
{
    const auto session = CreateMutexW(nullptr, FALSE, nullptr);
    if (!session) return 1;
    RecoveryProcess recovery(session);
    if (!recovery.arm({{first, original, std::nullopt}})) {
        CloseHandle(session);
        return 1;
    }
    if (commit) recovery.disarm();
    std::ofstream("armed", std::ios::binary) << "ready";
    Sleep(INFINITE);
    return 1;
}

void runRecoveryTest(bool commit)
{
    const auto root = std::filesystem::current_path() /
        (L"recovery-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    require(std::filesystem::create_directory(root), "must create isolated recovery fixture");
    struct Fixture {
        std::filesystem::path directory;
        HANDLE process{};
        ~Fixture() {
            if (process) {
                if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
                    TerminateProcess(process, 71);
                    WaitForSingleObject(process, 2000);
                }
                CloseHandle(process);
            }
            std::error_code ignored;
            std::filesystem::remove(directory / "armed", ignored);
            std::filesystem::remove(directory / "restored", ignored);
            std::filesystem::remove(directory, ignored);
        }
    } fixture{root};
    std::wstring exe(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    require(length > 0 && length < exe.size(), "must find test executable");
    exe.resize(length);
    auto command = L"\"" + exe + L"\" " + (commit ? L"--recovery-parent-commit" : L"--recovery-parent-crash");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, root.c_str(), &startup, &info) != FALSE, "must launch crash fixture");
    CloseHandle(info.hThread);
    fixture.process = info.hProcess;
    require(waitForFile(root / "armed", std::chrono::seconds(7)), "watchdog must acknowledge the validated snapshot");
    require(TerminateProcess(fixture.process, 71) != FALSE, "must terminate only the isolated test process");
    require(WaitForSingleObject(fixture.process, 2000) == WAIT_OBJECT_0, "test process must stop");
    if (commit) {
        require(!waitForFile(root / "restored", std::chrono::milliseconds(400)),
                "committed mode must not be rolled back");
    } else {
        require(waitForFile(root / "restored", std::chrono::seconds(5)),
                "separate process must restore the previous mode after termination");
    }
}

int probe()
{
    WindowsDisplay backend;
    const auto displays = backend.read();
    if (displays.empty()) { std::cerr << "No active desktop displays.\n"; return 1; }
    int valid = 0;
    for (const auto& display : displays) {
        std::wcout << display.target.device << L": " << display.current.width << L"x" << display.current.height
                   << L" @ " << display.current.hz << L" Hz; " << display.modes.size() << L" modes; DPI ";
        if (display.scale) std::wcout << *display.scale << L"%";
        else std::wcout << L"unavailable";
        const auto error = backend.testMode(display.target, display.current);
        std::wcout << (error.empty() ? L"; CDS_TEST passed\n" : L"; CDS_TEST failed\n");
        if (error.empty()) ++valid;
    }
    return valid == static_cast<int>(displays.size()) ? 0 : 1;
}
}

int main(int argc, char** argv)
{
    FakeDisplay fixture;
    fixture.at(first).current = replacement;
    fixture.recoveryMarker = "restored";
    if (const auto worker = runRecoveryWorker(fixture)) return *worker;
    if (argc == 2) {
        const std::string_view option(argv[1]);
        if (option == "--probe") return probe();
        if (option == "--recovery-parent-crash") return recoveryParent(false);
        if (option == "--recovery-parent-commit") return recoveryParent(true);
    }
    try {
        runTests();
        testProfiles();
        runRecoveryTest(false);
        runRecoveryTest(true);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Display transaction tests passed.\n";
}
