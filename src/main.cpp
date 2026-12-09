#include "windows_display.h"
#include "recovery.h"
#include "resource_ids.h"
#include "version.h"
#include "profiles.h"
#include "strings.h"
#include "commands.h"

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <d3d11.h>
#include <wrl/client.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <cfloat>
#include <filesystem>
#include <string_view>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using Microsoft::WRL::ComPtr;

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> view;

    bool create(HWND window)
    {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 2;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = window;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        auto status = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &desc, &swap, &device, nullptr, &context);
        if (status == DXGI_ERROR_UNSUPPORTED) {
            status = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION, &desc, &swap, &device, nullptr, &context);
        }
        return SUCCEEDED(status) && createTarget();
    }

    bool createTarget()
    {
        ComPtr<ID3D11Texture2D> buffer;
        return SUCCEEDED(swap->GetBuffer(0, IID_PPV_ARGS(&buffer))) &&
               SUCCEEDED(device->CreateRenderTargetView(buffer.Get(), nullptr, &view));
    }

    bool resize()
    {
        context->OMSetRenderTargets(0, nullptr, nullptr);
        view.Reset();
        return SUCCEEDED(swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0)) && createTarget();
    }

    HRESULT present(UINT sync = 1)
    {
        constexpr float clear[]{0.95f, 0.96f, 0.98f, 1.0f};
        auto* target = view.Get();
        context->OMSetRenderTargets(1, &target, nullptr);
        context->ClearRenderTargetView(target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        return swap->Present(sync, 0);
    }
};

std::string resolution(Mode mode)
{
    return std::to_string(mode.width) + " × " + std::to_string(mode.height);
}

std::string displayLabel(const Display& display, const std::string& language)
{
    return utf8(display.label) + (display.primary ? translate(language, " · 主屏") : "");
}

struct Editor {
    Target target;
    Mode mode;
    std::optional<int> scale;
};

constexpr int windowWidth = 480;
constexpr int windowHeight = 260;
constexpr int titleHeight = 34;
constexpr int titleButtonWidth = 36;

struct CurrentContext {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit CurrentContext(ImGuiContext* context) { ImGui::SetCurrentContext(context); }
    ~CurrentContext() { ImGui::SetCurrentContext(previous); }
};

struct App;
struct Panel {
    App& app;
    bool profiles;
    HWND window{};
    Graphics graphics;
    ImGuiContext* context{};
    ImGuiStyle baseStyle{};
    UINT dpi{};
    bool resized{};

    const char* caption() const;
    void show(HWND owner);
    void close() const { if (window) ShowWindow(window, SW_HIDE); }
    void render();
    void destroy();
};

void loadFont();
LRESULT CALLBACK panelProc(HWND, UINT, WPARAM, LPARAM);

RECT positionWindow(std::optional<WindowPosition> saved, int width, int height)
{
    POINT anchor{};
    GetCursorPos(&anchor);
    if (saved) anchor = {saved->x, saved->y};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor))
        return {CW_USEDEFAULT, CW_USEDEFAULT, width, height};

    const auto& work = monitor.rcWork;
    const LONG x = saved ? std::clamp(static_cast<LONG>(saved->x), work.left, std::max(work.left, work.right - width))
                         : work.left + std::max(0L, (work.right - work.left - width) / 2);
    const LONG y = saved ? std::clamp(static_cast<LONG>(saved->y), work.top, std::max(work.top, work.bottom - height))
                         : work.top + std::max(0L, (work.bottom - work.top - height) / 2);
    return {x, y, x + width, y + height};
}

void prepareStyle()
{
    auto& style = ImGui::GetStyle();
    style.WindowPadding = {12, 9};
    style.WindowBorderSize = 1;
    style.WindowRounding = 0;
    style.FrameBorderSize = 1;
    style.CellPadding = {8, 2};
    style.FramePadding = {8, 4};
    style.ItemSpacing = {7, 6};
    style.FrameRounding = 4;
    style.PopupRounding = 6;
}
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT trayExit = WM_APP + 2;
constexpr int hotkeyBase = 100;
constexpr ULONG_PTR commandMessage = 0x52535001;
constexpr auto maxProfiles = 128u;

void setPalette(bool dark)
{
    auto* colors = ImGui::GetStyle().Colors;
    if (dark) ImGui::StyleColorsDark();
    else ImGui::StyleColorsLight();

    const auto paint = [colors, dark](ImGuiCol role, ImU32 light, ImU32 night) {
        colors[role] = ImGui::ColorConvertU32ToFloat4(dark ? night : light);
    };
    paint(ImGuiCol_Text,              IM_COL32(25, 44, 63, 255),    IM_COL32(230, 237, 244, 255));
    paint(ImGuiCol_TextDisabled,      IM_COL32(76, 98, 120, 255),   IM_COL32(155, 174, 192, 255));
    paint(ImGuiCol_WindowBg,          IM_COL32(245, 248, 252, 255), IM_COL32(22, 29, 37, 255));
    paint(ImGuiCol_PopupBg,           IM_COL32(255, 255, 255, 255), IM_COL32(29, 39, 50, 255));
    paint(ImGuiCol_Border,            IM_COL32(165, 181, 199, 255), IM_COL32(65, 83, 101, 255));
    paint(ImGuiCol_Separator,         IM_COL32(211, 222, 234, 255), IM_COL32(55, 71, 86, 255));
    paint(ImGuiCol_FrameBg,           IM_COL32(255, 255, 255, 255), IM_COL32(33, 45, 57, 255));
    paint(ImGuiCol_FrameBgHovered,    IM_COL32(228, 239, 252, 255), IM_COL32(47, 67, 85, 255));
    paint(ImGuiCol_Header,            IM_COL32(211, 229, 248, 255), IM_COL32(45, 70, 90, 255));
    paint(ImGuiCol_HeaderHovered,     IM_COL32(222, 236, 251, 255), IM_COL32(50, 75, 96, 255));
    paint(ImGuiCol_HeaderActive,      IM_COL32(201, 222, 245, 255), IM_COL32(56, 86, 111, 255));
    paint(ImGuiCol_Button,            IM_COL32(224, 234, 246, 255), IM_COL32(40, 55, 69, 255));
    paint(ImGuiCol_ButtonHovered,     IM_COL32(207, 226, 248, 255), IM_COL32(49, 70, 90, 255));
    paint(ImGuiCol_ButtonActive,      IM_COL32(190, 215, 244, 255), IM_COL32(59, 85, 108, 255));
    paint(ImGuiCol_TitleBg,           IM_COL32(223, 234, 247, 255), IM_COL32(29, 39, 50, 255));
    paint(ImGuiCol_TitleBgActive,     IM_COL32(223, 234, 247, 255), IM_COL32(29, 39, 50, 255));
    paint(ImGuiCol_TableHeaderBg,     IM_COL32(229, 237, 247, 255), IM_COL32(29, 41, 53, 255));
    paint(ImGuiCol_TableBorderStrong, IM_COL32(194, 209, 225, 255), IM_COL32(63, 82, 100, 255));
    paint(ImGuiCol_TableBorderLight,  IM_COL32(218, 228, 239, 255), IM_COL32(52, 68, 84, 255));
    paint(ImGuiCol_TableRowBgAlt,     IM_COL32(237, 243, 250, 255), IM_COL32(26, 35, 44, 255));
}

bool titleIcon(const char* id, ImVec2 size, bool dark, bool close, float dpi, const char* tooltip)
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    if (close) {
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.73f, .18f, .23f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.62f, .13f, .17f, 1));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    const bool pressed = ImGui::Button(id, size);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(close ? 3 : 1);
    const auto min = ImGui::GetItemRectMin();
    const ImVec2 center{min.x + size.x / 2, min.y + size.y / 2};
    auto* draw = ImGui::GetWindowDrawList();
    const auto color = close && ImGui::IsItemHovered() ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiCol_Text);
    const auto line = [&](float x, float y, float endX, float endY) {
        draw->AddLine({center.x + x * dpi, center.y + y * dpi},
                      {center.x + endX * dpi, center.y + endY * dpi}, color, 1.4f * dpi);
    };
    if (close) {
        line(-4, -4, 4, 4);
        line(4, -4, -4, 4);
    } else if (dark) {
        draw->AddCircle(center, 3.4f * dpi, color, 0, 1.3f * dpi);
        for (int i = 0; i < 8; ++i) {
            const float angle = static_cast<float>(i) * 0.7853982f;
            const float x = std::cos(angle), y = std::sin(angle);
            line(x * 5.2f, y * 5.2f, x * 7.2f, y * 7.2f);
        }
    } else {
        draw->PathArcTo(center, 6.2f * dpi, .04f, 4.48f, 24);
        draw->PathArcTo({center.x + 3.5f * dpi, center.y - 3.1f * dpi},
                        4.8f * dpi, 3.9f, .68f, 18);
        draw->PathStroke(color, ImDrawFlags_Closed, 1.3f * dpi);
    }
    ImGui::SetItemTooltip("%s", tooltip);
    return pressed;
}

struct App {
    WindowsDisplay backend;
    RecoveryProcess recovery;
    DisplayTrial trial{backend, &recovery};

    explicit App(HANDLE session) : recovery(session) {}
    std::vector<Display> displays;
    std::vector<Editor> edits;
    size_t selected{};
    std::string status;
    bool topologyChanged{};
    bool resized{};
    Preferences settings;
    Panel settingsPanel{*this, false};
    Panel profilesPanel{*this, true};
    ImGuiContext* mainContext{};
    bool positionDirty{};
    void rememberPosition(HWND window);
    void drawSettings(float dpi);
    void drawProfileEditor(HWND window, float dpi);
    std::filesystem::path path = preferencesPath();
    // Keep one spare registration slot while replacing an existing profile's shortcut.
    std::array<Shortcut, maxProfiles + 1> registered{};
    bool trayAdded{};
    bool trayV4{};
    bool readOnlyPreferences{};
    UINT taskbarCreated{};
    int selectedProfile{-1};
    int editingProfile{-1};
    bool focusProfileName{};
    unsigned profileEditRevision{};
    std::array<char, 256> profileName{};
    Shortcut shortcut;
    bool recordingShortcut{};
    bool allDisplays{};
    bool captureValues{true};
    HANDLE activeProcess{};
    DWORD candidateProcess{};
    DisplayTrial::Clock::time_point nextPoll{};
    DisplayTrial::Clock::time_point candidateSince{};
    std::string restoreProfile;
    std::array<char, 256> executableName{};
    std::string ruleApply;
    std::string ruleRestore;

    void checkAutomation();
    void drawRule(float dpi);

    const char* tr(const char* text) const { return translate(settings.language, text); }
    std::string widget(const char* text, const char* id) const { return std::string(tr(text)) + "###" + id; }
    bool store(Preferences updated);
    bool registerShortcut(HWND window, Shortcut key);
    void hotkeys(HWND window);
    void recordShortcut(Shortcut key);
    void addTray(HWND window);
    void removeTray(HWND window);
    void show(HWND window);
    void trayMenu(HWND window);
    void start(std::vector<DisplayChange> requests);
    void applyProfile(HWND window, size_t index);
    void selectProfile(int index);
    void beginProfile(int index);
    void saveProfile(HWND window);
    void drawProfiles(HWND window, float dpi, float bodyWidth, float actionWidth);

    void refresh()
    {
        const auto selectedTarget = selected < edits.size() ? edits[selected].target : Target{};
        displays = backend.read();
        edits.clear();
        selected = 0;
        for (const auto& display : displays) {
            if (display.target == selectedTarget) selected = edits.size();
            edits.push_back({display.target, display.current, display.scale});
        }
    }

    void checkTimer()
    {
        if (auto result = trial.tick(DisplayTrial::Clock::now())) {
            status = std::move(*result);
            refresh();
        }
    }

    void draw(HWND window);
};

void App::checkAutomation()
{
    if (trial.pending()) return;
    const auto now = DisplayTrial::Clock::now();
    if (now < nextPoll) return;
    nextPoll = now + std::chrono::milliseconds(200);
    if (activeProcess) {
        if (WaitForSingleObject(activeProcess, 0) != WAIT_OBJECT_0) return;
        CloseHandle(activeProcess);
        activeProcess = nullptr;
        const auto* profile = findProfile(settings, restoreProfile);
        if (!profile) {
            status = "没有可用的恢复方案";
            return;
        }
        status.clear();
        const auto requests = resolveProfile(*profile, backend.read(), status);
        if (status.empty()) runSilent(backend, trial, settings, requests, status);
        refresh();
        return;
    }

    const auto& rule = settings.rule;
    if (rule.executable.empty() || rule.apply.empty() || rule.restore.empty()) return;
    DWORD pid{};
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != candidateProcess) {
        candidateProcess = pid;
        candidateSince = now;
        return;
    }
    if (!pid || pid == GetCurrentProcessId() || now - candidateSince < std::chrono::milliseconds(400)) return;
    // Try a focused process once. Switching focus away and back makes this eligible again.
    candidateSince = DisplayTrial::Clock::time_point::max();
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process) return;
    std::wstring exe(32768, L'\0');
    DWORD length = static_cast<DWORD>(exe.size());
    const bool named = QueryFullProcessImageNameW(process, 0, exe.data(), &length) != FALSE;
    exe.resize(length);
    const auto base = std::filesystem::path(exe).filename().wstring();
    if (!named || CompareStringOrdinal(base.c_str(), -1, utf16(rule.executable).c_str(), -1, TRUE) != CSTR_EQUAL) {
        CloseHandle(process);
        return;
    }
    const auto* activate = findProfile(settings, rule.apply);
    const auto* restore = findProfile(settings, rule.restore);
    if (!activate || !restore) { CloseHandle(process); status = "没有可用的恢复方案"; return; }

    const auto active = backend.read();
    status.clear();
    const auto fallback = resolveProfile(*restore, active, status);
    if (status.empty() && !mayApplySilently(active, settings, fallback))
        status = "静默切换仅支持已确认的显示配置";
    const auto requests = status.empty() ? resolveProfile(*activate, active, status) : std::vector<DisplayChange>{};
    if (status.empty() && runSilent(backend, trial, settings, requests, status) == CommandResult::Success) {
        activeProcess = process;
        restoreProfile = restore->name;
    } else {
        CloseHandle(process);
    }
    refresh();
}

void App::drawRule(float dpi)
{
    ImGui::SetNextItemWidth(300 * dpi);
    ImGui::InputTextWithHint("##executable", "game.exe", executableName.data(), executableName.size());
    const auto choose = [&](const char* caption, const char* id, std::string& choice) {
        ImGui::SetNextItemWidth(154 * dpi);
        if (!ImGui::BeginCombo(widget(caption, id).c_str(), choice.empty() ? tr("选择方案") : choice.c_str())) return;
        for (size_t index = 0; index < settings.profiles.size(); ++index) {
            const auto& profile = settings.profiles[index];
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::Selectable(profile.name.c_str(), profile.name == choice)) choice = profile.name;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    };
    choose("获得焦点时", "focusApply", ruleApply);
    choose("退出后恢复", "focusRestore", ruleRestore);
    ImGui::BeginDisabled(activeProcess != nullptr);
    if (ImGui::Button(widget("保存联动规则", "saveFocusRule").c_str())) {
        const std::string exe = executableName.data();
        const auto wide = utf16(exe);
        if (wide.size() < 5 || exe.find_first_of("\\/:") != std::string::npos ||
            CompareStringOrdinal(wide.c_str() + wide.size() - 4, 4, L".exe", 4, TRUE) != CSTR_EQUAL ||
            !findProfile(settings, ruleApply) || !findProfile(settings, ruleRestore)) {
            status = "请输入程序文件名并选择两个方案";
        } else {
            auto updated = settings;
            updated.rule = {exe, ruleApply, ruleRestore};
            rememberDisplays(updated, backend.read());
            if (store(std::move(updated))) status = "联动规则已保存";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(widget("停用", "disableFocusRule").c_str())) {
        auto updated = settings;
        updated.rule = {};
        if (store(std::move(updated))) {
            executableName.fill(0);
            ruleApply.clear();
            ruleRestore.clear();
            status = "联动规则已停用";
        }
    }
    ImGui::EndDisabled();
    if (!status.empty()) ImGui::TextWrapped("%s", translateStatus(settings.language, status).c_str());
}

bool App::store(Preferences updated)
{
    if (readOnlyPreferences || !writePreferences(path, updated)) {
        status = "无法保存设置";
        return false;
    }
    settings = std::move(updated);
    return true;
}

bool App::registerShortcut(HWND window, Shortcut key)
{
    if (!key || std::ranges::find(registered, key) != registered.end()) return true;
    const auto free = std::ranges::find(registered, Shortcut{});
    if (free == registered.end() || !validShortcut(key)) return false;
    const auto id = hotkeyBase + static_cast<int>(free - registered.begin());
    if (!RegisterHotKey(window, id, key.modifiers | MOD_NOREPEAT, key.key)) return false;
    *free = key;
    return true;
}

void App::hotkeys(HWND window)
{
    for (size_t slot = 0; slot < registered.size(); ++slot) {
        auto& key = registered[slot];
        if (key && std::ranges::find(settings.profiles, key, &Profile::shortcut) == settings.profiles.end()) {
            UnregisterHotKey(window, hotkeyBase + static_cast<int>(slot));
            key = {};
        }
    }
    for (const auto& profile : settings.profiles) {
        if (!registerShortcut(window, profile.shortcut))
            status = "快捷键已被占用：" + shortcutText(profile.shortcut);
    }
}

void App::recordShortcut(Shortcut key)
{
    if (!validShortcut(key)) {
        status = "请使用修饰键组合或 F1 至 F11";
        return;
    }
    shortcut = key;
    recordingShortcut = false;
    status.clear();
}

NOTIFYICONDATAW trayData(HWND window)
{
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uID = 1;
    return data;
}

void App::addTray(HWND window)
{
    auto data = trayData(window);
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = trayMessage;
    data.hIcon = reinterpret_cast<HICON>(SendMessageW(window, WM_GETICON, ICON_SMALL, 0));
    if (!data.hIcon) data.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(data.szTip, windowTitle);
    trayAdded = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
    if (trayAdded) {
        data.uVersion = NOTIFYICON_VERSION_4;
        trayV4 = Shell_NotifyIconW(NIM_SETVERSION, &data) != FALSE;
    } else {
        status = "无法创建托盘图标";
    }
}

void App::removeTray(HWND window)
{
    if (!trayAdded) return;
    auto data = trayData(window);
    Shell_NotifyIconW(NIM_DELETE, &data);
    trayAdded = false;
}

void App::show(HWND window)
{
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window);
}

void App::trayMenu(HWND window)
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto item = [&](UINT id, const std::string& label, UINT flags = 0) {
        AppendMenuW(menu, MF_STRING | flags, id, utf16(label).c_str());
    };
    item(1, tr("显示主窗口"));
    if (!settings.profiles.empty()) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (size_t i = 0; i < settings.profiles.size(); ++i) {
            const auto& profile = settings.profiles[i];
            auto label = profile.name;
            for (size_t pos = 0; (pos = label.find('&', pos)) != std::string::npos; pos += 2) label.insert(pos, 1, '&');
            if (profile.shortcut) label += "\t" + shortcutText(profile.shortcut);
            item(static_cast<UINT>(i + 10), label, trial.pending() ? MF_GRAYED : 0);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(2, tr("退出"));
    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(window);
    const auto picked = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                       cursor.x, cursor.y, 0, window, nullptr);
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (picked == 1) show(window);
    else if (picked == 2) PostMessageW(window, trayExit, 0, 0);
    else if (picked >= 10) applyProfile(window, static_cast<size_t>(picked - 10));
}

void App::start(std::vector<DisplayChange> requests)
{
    status = trial.start(requests, DisplayTrial::Clock::now());
    if (status.empty()) status = trial.pending() ? "正在试用新设置" : "显示设置已是所选值";
    refresh();
}

void App::applyProfile(HWND window, size_t index)
{
    if (index >= settings.profiles.size()) return;
    show(window);
    if (trial.pending()) return;
    selectProfile(static_cast<int>(index));
    std::string error;
    auto requests = resolveProfile(settings.profiles[index], backend.read(), error);
    if (!error.empty()) status = std::move(error);
    else start(std::move(requests));
}

void App::selectProfile(int index)
{
    selectedProfile = index;
    if (editingProfile != index && profilesPanel.window && IsWindowVisible(profilesPanel.window))
        beginProfile(index);
}

void App::beginProfile(int index)
{
    editingProfile = index;
    ++profileEditRevision;
    focusProfileName = index < 0;
    if (profilesPanel.window) SetWindowTextW(profilesPanel.window, utf16(profilesPanel.caption()).c_str());
    profileName.fill(0);
    shortcut = {};
    recordingShortcut = false;
    allDisplays = false;
    captureValues = index < 0;
    if (index < 0) return;
    const auto& profile = settings.profiles[static_cast<size_t>(index)];
    std::snprintf(profileName.data(), profileName.size(), "%s", profile.name.c_str());
    shortcut = profile.shortcut;
    allDisplays = profile.displays.front().placement.has_value() || profile.displays.size() > 1 || profile.legacyScaleAll;
}

void App::saveProfile(HWND window)
{
    std::string name = profileName.data();
    const auto first = name.find_first_not_of(" \t");
    if (first == std::string::npos) { status = "请输入方案名称"; return; }
    name = name.substr(first, name.find_last_not_of(" \t") - first + 1);
    if (editingProfile < 0 && settings.profiles.size() >= maxProfiles) {
        status = "已达到方案数量上限";
        return;
    }
    for (size_t i = 0; i < settings.profiles.size(); ++i) {
        if (static_cast<int>(i) == editingProfile) continue;
        const auto& other = settings.profiles[i];
        if (CompareStringOrdinal(utf16(name).c_str(), -1, utf16(other.name).c_str(), -1, TRUE) == CSTR_EQUAL) {
            status = "方案名称已存在";
            return;
        }
        if (shortcut && other.shortcut == shortcut) { status = "快捷键已被占用"; return; }
    }

    Profile replacement{name, {}, shortcut, false};
    if (!captureValues && editingProfile >= 0) {
        replacement = settings.profiles[editingProfile];
        replacement.name = name;
        replacement.shortcut = shortcut;
    }
    for (size_t i = 0; captureValues && i < edits.size(); ++i) {
        if (!allDisplays && i != selected) continue;
        const auto& edit = edits[i];
        if (edit.target.identity.empty()) { status = "无法确认目标显示器身份"; return; }
        replacement.displays.push_back({edit.target, edit.mode, edit.scale,
            allDisplays ? std::optional{displays[i].placement} : std::nullopt});
    }
    if (replacement.displays.empty()) return;

    // Preserve the old registration until saving the new shortcut succeeds.
    if (!registerShortcut(window, shortcut)) {
        status = "快捷键已被占用";
        return;
    }
    auto updated = settings;
    rememberDisplays(updated, backend.read());
    const auto index = editingProfile < 0 ? updated.profiles.size() : static_cast<size_t>(editingProfile);
    if (editingProfile < 0) updated.profiles.push_back(std::move(replacement));
    else {
        const auto previous = updated.profiles[index].name;
        if (updated.rule.apply == previous) updated.rule.apply = name;
        if (updated.rule.restore == previous) updated.rule.restore = name;
        if (restoreProfile == previous && activeProcess) { status = "程序联动正在运行"; hotkeys(window); return; }
        updated.profiles[index] = std::move(replacement);
    }
    if (store(std::move(updated))) {
        selectedProfile = static_cast<int>(index);
        beginProfile(selectedProfile);
        status = "方案已保存";
    }
    hotkeys(window);
}

void App::drawProfiles(HWND window, float dpi, float bodyWidth, float actionWidth)
{
    const auto preview = selectedProfile < 0 ? tr("选择方案") : settings.profiles[selectedProfile].name.c_str();
    const auto spacing = ImGui::GetStyle().ItemSpacing.x;
    const auto manageWidth = 86 * dpi;
    const auto manageX = bodyWidth - actionWidth - manageWidth - spacing;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("方案"));
    ImGui::SameLine(79 * dpi);
    ImGui::SetNextItemWidth(manageX - 79 * dpi - spacing);
    bool createProfile = false;
    if (ImGui::BeginCombo("##profile", preview)) {
        for (size_t i = 0; i < settings.profiles.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable("##selectProfile", selectedProfile == static_cast<int>(i), 0,
                                  {0, ImGui::GetTextLineHeight()})) selectProfile(static_cast<int>(i));
            const auto pos = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), settings.profiles[i].name.c_str());
            ImGui::PopID();
        }
        if (settings.profiles.empty())
            createProfile = ImGui::Selectable(widget("新建方案", "createFirstProfile").c_str());
        ImGui::EndCombo();
    }
    ImGui::SameLine(manageX);
    const bool manageProfile = ImGui::Button(widget("管理", "manage").c_str(), {manageWidth, 0});
    if (createProfile || manageProfile) {
        const int index = createProfile ? -1 : selectedProfile;
        if (index != editingProfile || !profilesPanel.window || !IsWindowVisible(profilesPanel.window))
            beginProfile(index);
        profilesPanel.show(window);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selectedProfile < 0);
    if (ImGui::Button(widget("试用方案", "tryProfile").c_str(), {actionWidth, 0}))
        applyProfile(window, static_cast<size_t>(selectedProfile));
    ImGui::EndDisabled();

}

void App::drawProfileEditor(HWND window, float dpi)
{
    const bool editing = editingProfile >= 0;
    const auto& style = ImGui::GetStyle();
    const auto newLabel = widget("新建方案", "newProfile");
    const float newButtonWidth = ImGui::CalcTextSize(tr("新建方案")).x + 2 * style.FramePadding.x;
    ImGui::SetNextItemWidth(editing ? -(newButtonWidth + style.ItemSpacing.x) : -FLT_MIN);
    // A different profile must not reuse ImGui's active text-edit buffer.
    ImGui::PushID(static_cast<int>(profileEditRevision));
    if (focusProfileName) {
        ImGui::SetKeyboardFocusHere();
        focusProfileName = false;
    }
    ImGui::InputTextWithHint("##profileName", tr("方案名称"), profileName.data(), profileName.size());
    ImGui::PopID();
    if (editing) {
        ImGui::SameLine();
        if (ImGui::Button(newLabel.c_str(), {newButtonWidth, 0})) beginProfile(-1);
    }

    if (editingProfile >= 0) {
        ImGui::Checkbox(widget("更新显示设置", "captureValues").c_str(), &captureValues);
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(!captureValues);
    ImGui::Checkbox(widget("全部活动显示器", "allDisplays").c_str(), &allDisplays);
    ImGui::EndDisabled();
    ImGui::TextDisabled("%s", tr("按当前待应用值保存"));

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("全局快捷键"));
    ImGui::SameLine();
    const std::string keyLabel = recordingShortcut ? tr("按下快捷键") :
        shortcut ? shortcutText(shortcut) : tr("无");
    const float clearWidth = ImGui::CalcTextSize(tr("清除")).x + 2 * style.FramePadding.x;
    const float keyWidth = std::min(ImGui::GetContentRegionAvail().x - clearWidth - style.ItemSpacing.x,
                                    std::max(132 * dpi, ImGui::CalcTextSize(keyLabel.c_str()).x + 2 * style.FramePadding.x));
    if (ImGui::Button((keyLabel + "###shortcut").c_str(), {std::max(1.0f, keyWidth), 0})) {
        recordingShortcut = !recordingShortcut;
        status.clear();
    }
    ImGui::SetItemTooltip("%s", tr("点击录入，Esc 取消"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!shortcut);
    if (ImGui::Button(widget("清除", "clearShortcut").c_str())) {
        shortcut = {};
        recordingShortcut = false;
    }
    ImGui::EndDisabled();

    ImGui::BeginDisabled(recordingShortcut);
    if (ImGui::Button(widget(editingProfile < 0 ? "保存方案" : "更新方案", "saveProfile").c_str()))
        saveProfile(window);
    ImGui::EndDisabled();
    if (editingProfile >= 0) {
        ImGui::SameLine();
        if (ImGui::Button(widget("删除方案", "deleteProfile").c_str())) {
            auto updated = settings;
            const auto deleted = updated.profiles[editingProfile].name;
            if (activeProcess && restoreProfile == deleted) {
                status = "程序联动正在运行";
            } else {
                if (updated.rule.apply == deleted || updated.rule.restore == deleted) updated.rule = {};
                updated.profiles.erase(updated.profiles.begin() + editingProfile);
                if (store(std::move(updated))) {
                    selectedProfile = -1;
                    beginProfile(-1);
                    status = "方案已删除";
                    hotkeys(window);
                }
            }
        }
    }
    if (!status.empty()) {
        ImGui::SameLine();
        const float available = ImGui::GetContentRegionAvail().x;
        if (available > 0.0f) {
            const auto message = translateStatus(settings.language, status);
            const float textWidth = ImGui::CalcTextSize(message.c_str()).x;
            const auto start = ImGui::GetCursorScreenPos();
            const float height = ImGui::GetFrameHeight();
            auto* draw = ImGui::GetWindowDrawList();
            draw->PushClipRect(start, {start.x + available, start.y + height}, true);
            draw->AddText({start.x + std::max(0.0f, available - textWidth), start.y + style.FramePadding.y},
                          ImGui::GetColorU32(ImGuiCol_Text), message.c_str());
            draw->PopClipRect();
            ImGui::Dummy({available, height});
            if (textWidth > available) ImGui::SetItemTooltip("%s", message.c_str());
        }
    }
}

void App::draw(HWND window)
{
    const auto* viewport = ImGui::GetMainViewport();
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    const float caption = titleHeight * dpi;
    const float buttonWidth = titleButtonWidth * dpi;
    const float inset = 12 * dpi;
    const float width = viewport->WorkSize.x;
    const auto origin = viewport->WorkPos;

    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("ResScale", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();

    auto* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled({origin.x + 1, origin.y + 1}, {origin.x + width - 1, origin.y + caption},
                            ImGui::GetColorU32(ImGuiCol_TitleBg));

    const auto titleSize = ImGui::CalcTextSize(title);
    drawList->AddText({origin.x + (width - titleSize.x) / 2, origin.y + (caption - titleSize.y) / 2},
                      ImGui::GetColorU32(ImGuiCol_Text), title);
    drawList->AddLine({origin.x + 1, origin.y + caption}, {origin.x + width - 1, origin.y + caption},
                      ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::SetCursorPos({width - 3 * buttonWidth - 1, 1});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    if (ImGui::Button("##settings", {buttonWidth, caption - 1})) settingsPanel.show(window);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    const auto gearMin = ImGui::GetItemRectMin();
    const ImVec2 gearCenter{gearMin.x + buttonWidth / 2, gearMin.y + (caption - 1) / 2};
    const auto ink = ImGui::GetColorU32(ImGuiCol_Text);
    for (int point = 0; point < 32; ++point) {
        const auto angle = static_cast<float>(point) * 0.19634954f;
        const float radius = (point % 4 == 0 || point % 4 == 3 ? 7.3f : 5.65f) * dpi;
        drawList->PathLineTo({gearCenter.x + std::cos(angle) * radius,
                              gearCenter.y + std::sin(angle) * radius});
    }
    drawList->PathStroke(ink, ImDrawFlags_Closed, 1.15f * dpi);
    drawList->AddCircle(gearCenter, 2.5f * dpi, ink, 0, 1.1f * dpi);
    ImGui::SetItemTooltip("%s", tr("设置"));
    ImGui::SameLine(0, 0);
    if (titleIcon("##theme", {buttonWidth, caption - 1}, settings.dark, false, dpi,
                  tr(settings.dark ? "切换浅色主题" : "切换深色主题"))) {
        auto updated = settings;
        updated.dark = !updated.dark;
        store(std::move(updated));
    }
    ImGui::SameLine(0, 0);
    if (titleIcon("##close", {buttonWidth, caption - 1}, settings.dark, true, dpi,
                  tr(settings.closeToTray && trayAdded ? "隐藏到托盘" : "关闭")))
        PostMessageW(window, WM_CLOSE, 0, 0);

    ImGui::SetCursorPos({inset, caption + 8 * dpi});
    const float bodyWidth = width - 2 * inset;
    const float bodyHeight = viewport->WorkSize.y - caption - 14 * dpi;
    ImGui::BeginChild("body", {bodyWidth, bodyHeight});
    if (displays.empty()) {
        ImGui::TextUnformatted(tr("没有活动显示器"));
        if (ImGui::Button(widget("重新检测", "detect").c_str())) refresh();
        ImGui::EndChild();
        ImGui::End();
        return;
    }

    ImGui::BeginDisabled(trial.pending());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("显示器"));
    ImGui::SameLine(79 * dpi);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##display", displayLabel(displays[selected], settings.language).c_str())) {
        for (size_t index = 0; index < displays.size(); ++index) {
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::Selectable(displayLabel(displays[index], settings.language).c_str(), selected == index)) selected = index;
            if (selected == index) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    const auto& display = displays[selected];
    auto& edit = edits[selected];
    if (ImGui::BeginTable("settings", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersOuter |
                                       ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(tr("项目"), ImGuiTableColumnFlags_WidthFixed, 70 * dpi);
        ImGui::TableSetupColumn(tr("当前值"), ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableSetupColumn(tr("待应用值"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();

        const auto row = [](const char* label, const std::string& current) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(current.c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
        };

        row(tr("分辨率"), resolution(display.current));
        ImGui::BeginDisabled(display.target.identity.empty());
        if (ImGui::BeginCombo("##resolution", resolution(edit.mode).c_str())) {
            std::optional<Mode> previous;
            for (Mode mode : display.modes) {
                if (previous && previous->width == mode.width && previous->height == mode.height) continue;
                previous = mode;
                const bool active = edit.mode.width == mode.width && edit.mode.height == mode.height;
                if (ImGui::Selectable(resolution(mode).c_str(), active)) {
                    const Mode preferred{mode.width, mode.height, edit.mode.hz};
                    edit.mode = std::ranges::find(display.modes, preferred) != display.modes.end() ? preferred : mode;
                }
                if (active) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        row(tr("刷新率"), std::to_string(display.current.hz) + " Hz");
        const auto hz = std::to_string(edit.mode.hz) + " Hz";
        if (ImGui::BeginCombo("##refresh", hz.c_str())) {
            for (Mode mode : display.modes) {
                if (mode.width != edit.mode.width || mode.height != edit.mode.height) continue;
                const auto label = std::to_string(mode.hz) + " Hz";
                const bool active = mode == edit.mode;
                if (ImGui::Selectable(label.c_str(), active)) edit.mode = mode;
                if (active) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        row(tr("缩放"), display.scale ? std::to_string(*display.scale) + "%" : tr("不可用"));
        ImGui::BeginDisabled(display.scales.empty());
        const auto scale = edit.scale ? std::to_string(*edit.scale) + "%" : tr("不可用");
        if (ImGui::BeginCombo("##scale", scale.c_str())) {
            for (int value : display.scales) {
                const auto label = std::to_string(value) + "%";
                const bool active = edit.scale == value;
                if (ImGui::Selectable(label.c_str(), active)) edit.scale = value;
                if (active) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::EndTable();
    }

    std::vector<DisplayChange> changes;
    for (size_t index = 0; index < edits.size(); ++index) {
        const auto& candidate = edits[index];
        const auto& original = displays[index];
        if (candidate.mode != original.current || candidate.scale != original.scale)
            changes.push_back({candidate.target,
                candidate.mode != original.current ? std::optional{candidate.mode} : std::nullopt,
                candidate.scale != original.scale ? candidate.scale : std::nullopt});
    }

    const float actionWidth = 106 * dpi;
    const float refreshWidth = 86 * dpi;
    const auto spacing = ImGui::GetStyle().ItemSpacing.x;
    const auto refreshX = bodyWidth - actionWidth - refreshWidth - spacing;
    const auto result = !changes.empty() ? formatCount(settings.language, "待应用屏幕数量", "{n} 台屏幕有变更", changes.size())
        : status.empty() ? tr("无待应用变更") : translateStatus(settings.language, status);
    const ImVec2 statusSize{refreshX - spacing, ImGui::GetFrameHeight()};
    const auto statusPos = ImGui::GetCursorScreenPos();
    drawList->PushClipRect(statusPos, {statusPos.x + statusSize.x, statusPos.y + statusSize.y}, true);
    const auto statusColor = status.empty() && changes.empty() ? ImGuiCol_TextDisabled : ImGuiCol_Text;
    drawList->AddText({statusPos.x, statusPos.y + ImGui::GetStyle().FramePadding.y},
                      ImGui::GetColorU32(statusColor), result.c_str());
    drawList->PopClipRect();
    ImGui::Dummy(statusSize);
    if (ImGui::CalcTextSize(result.c_str()).x > statusSize.x) ImGui::SetItemTooltip("%s", result.c_str());
    ImGui::SameLine(refreshX);
    const bool reload = ImGui::Button(widget("重新检测", "detect").c_str(), {refreshWidth, 0});
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.13f, .37f, .64f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.16f, .44f, .75f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.10f, .31f, .58f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    ImGui::BeginDisabled(changes.empty());
    const bool apply = ImGui::Button(widget("试用设置", "trySettings").c_str(), {actionWidth, 0});
    ImGui::EndDisabled();
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();

    if (reload) refresh();
    if (apply) start(std::move(changes));
    ImGui::BeginDisabled(trial.pending());
    drawProfiles(window, dpi, bodyWidth, actionWidth);
    ImGui::EndDisabled();

    const auto confirmationTitle = widget("保留新显示设置？", "displayTrial");
    if (trial.pending() && !ImGui::IsPopupOpen(confirmationTitle.c_str())) ImGui::OpenPopup(confirmationTitle.c_str());
    ImGui::SetNextWindowPos({origin.x + width / 2, origin.y + viewport->WorkSize.y / 2},
                            ImGuiCond_Appearing, {.5f, .5f});
    if (ImGui::BeginPopupModal(confirmationTitle.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!trial.pending()) {
            ImGui::CloseCurrentPopup();
        } else {
            const auto seconds = std::max(0.0, std::ceil(std::chrono::duration<double>(
                trial.deadline() - DisplayTrial::Clock::now()).count()));
            const auto countdown = formatCount(settings.language, "恢复倒计时", "{n} 秒后自动恢复原设置。",
                                               static_cast<size_t>(seconds));
            ImGui::TextUnformatted(countdown.c_str());
            if (ImGui::Button(widget("保留设置", "keep").c_str())) {
                status = trial.keep(DisplayTrial::Clock::now());
                if (status.empty()) {
                    auto updated = settings;
                    rememberDisplays(updated, backend.read());
                    if (store(std::move(updated))) status = "新显示设置已保留";
                }
                refresh();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(widget("立即恢复", "revert").c_str())) {
                status = trial.revert();
                status = status.empty() ? "已恢复原显示设置" : "恢复失败：" + status;
                refresh();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    ImGui::EndChild();
    ImGui::End();
}

void App::rememberPosition(HWND window)
{
    RECT bounds{};
    if (!GetWindowRect(window, &bounds)) return;
    if (settings.position && settings.position->x == bounds.left && settings.position->y == bounds.top) return;
    auto updated = settings;
    updated.position = WindowPosition{bounds.left, bounds.top};
    positionDirty = !store(std::move(updated));
}

void App::drawSettings(float dpi)
{
    const auto& catalog = languages();
    const auto selectedLanguage = std::ranges::find(catalog, settings.language, &LanguagePack::id);
    const auto* preview = selectedLanguage == catalog.end() ? "简体中文" : selectedLanguage->name.c_str();
    ImGui::SetNextItemWidth(128 * dpi);
    if (ImGui::BeginCombo(widget("语言", "language").c_str(), preview)) {
        for (size_t index = 0; index < catalog.size(); ++index) {
            const auto& language = catalog[index];
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::Selectable(language.name.c_str(), language.id == settings.language)) {
                auto updated = settings;
                updated.language = language.id;
                store(std::move(updated));
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine(0.0f, 12 * dpi);
    auto closeToTray = settings.closeToTray;
    if (ImGui::Checkbox(widget("关闭时驻留托盘", "closeToTray").c_str(), &closeToTray)) {
        auto updated = settings;
        updated.closeToTray = closeToTray;
        store(std::move(updated));
    }
    if (ImGui::TreeNode(widget("程序联动", "focusRules").c_str())) {
        drawRule(dpi);
        ImGui::TreePop();
    }
    if (status == "无法保存设置") ImGui::TextWrapped("%s", tr("配置保存失败"));
}

const char* Panel::caption() const
{
    return app.tr(!profiles ? "设置" : app.editingProfile < 0 ? "新建方案" : "管理方案");
}

void Panel::show(HWND owner)
{
    if (!window) {
        const auto instance = GetModuleHandleW(nullptr);
        constexpr auto panelClass = L"ResScaleProPanel";
        WNDCLASSEXW type{};
        type.cbSize = sizeof(type);
        type.lpfnWndProc = panelProc;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.lpszClassName = panelClass;
        if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

        const auto scale = static_cast<int>(GetDpiForWindow(owner));
        RECT parent{};
        GetWindowRect(owner, &parent);
        const auto width = MulDiv(400, scale, 96);
        const auto height = MulDiv(profiles ? 222 : 134, scale, 96);
        const auto initial = positionWindow(WindowPosition{parent.right + 12, parent.top}, width, height);
        const auto label = utf16(this->caption());
        window = CreateWindowExW(WS_EX_TOOLWINDOW, panelClass, label.c_str(), WS_POPUP | WS_SYSMENU,
            initial.left, initial.top, width, height, owner, nullptr, instance, this);
        if (!window) return;
        const auto ownDpi = static_cast<int>(GetDpiForWindow(window));
        if (ownDpi != scale) {
            const auto ownWidth = MulDiv(400, ownDpi, 96);
            const auto ownHeight = MulDiv(profiles ? 222 : 134, ownDpi, 96);
            const auto bounds = positionWindow(WindowPosition{initial.left, initial.top}, ownWidth, ownHeight);
            SetWindowPos(window, nullptr, bounds.left, bounds.top, ownWidth, ownHeight, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (!graphics.create(window)) {
            DestroyWindow(window);
            window = nullptr;
            return;
        }
        const CurrentContext restore(nullptr);
        context = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        loadFont();
        prepareStyle();
        baseStyle = ImGui::GetStyle();
        ImGui_ImplWin32_Init(window);
        ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());
    }

    SetWindowTextW(window, utf16(this->caption()).c_str());
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
}

void Panel::render()
{
    if (!window || !IsWindowVisible(window)) return;
    const CurrentContext current(context);
    if (resized) {
        resized = false;
        if (!graphics.resize()) { close(); return; }
    }
    const auto currentDpi = GetDpiForWindow(window);
    if (currentDpi != dpi) {
        dpi = currentDpi;
        auto& style = ImGui::GetStyle();
        style = baseStyle;
        style.FontScaleDpi = static_cast<float>(dpi) / 96.0f;
        style.ScaleAllSizes(style.FontScaleDpi);
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    setPalette(app.settings.dark);
    const auto* viewport = ImGui::GetMainViewport();
    const auto origin = viewport->WorkPos;
    const auto width = viewport->WorkSize.x;
    const auto caption = titleHeight * scale;
    const auto buttonWidth = titleButtonWidth * scale;
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("Auxiliary###Panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                              ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled({origin.x + 1, origin.y + 1}, {origin.x + width - 1, origin.y + caption},
                        ImGui::GetColorU32(ImGuiCol_TitleBg));
    list->AddLine({origin.x + 1, origin.y + caption}, {origin.x + width - 1, origin.y + caption},
                  ImGui::GetColorU32(ImGuiCol_Border));
    const auto* label = this->caption();
    const auto size = ImGui::CalcTextSize(label);
    list->AddText({origin.x + (width - size.x) / 2, origin.y + (caption - size.y) / 2},
                  ImGui::GetColorU32(ImGuiCol_Text), label);
    ImGui::SetCursorPos({width - buttonWidth - 1, 1});
    if (titleIcon("##closePanel", {buttonWidth, caption - 1}, app.settings.dark, true, scale, app.tr("关闭窗口")))
        close();
    ImGui::SetCursorPos({12 * scale, caption + 9 * scale});
    ImGui::BeginChild("panelBody", {width - 24 * scale, viewport->WorkSize.y - caption - 18 * scale});
    if (profiles) app.drawProfileEditor(GetWindow(window, GW_OWNER), scale);
    else app.drawSettings(scale);
    const auto desiredHeight = static_cast<int>(std::ceil(caption + 18 * scale + ImGui::GetCursorPosY()));
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    if (FAILED(graphics.present(0))) { close(); return; }
    RECT bounds{};
    if (IsWindowVisible(window) && GetWindowRect(window, &bounds)) {
        const auto height = std::clamp(desiredHeight, static_cast<int>(125 * scale), static_cast<int>(350 * scale));
        if (std::abs((bounds.bottom - bounds.top) - height) > 2)
            SetWindowPos(window, nullptr, 0, 0, bounds.right - bounds.left, height,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void Panel::destroy()
{
    if (!window) return;
    {
        const CurrentContext current(context);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(context);
        context = nullptr;
    }
    DestroyWindow(window);
    window = nullptr;
}

LRESULT CALLBACK panelProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* panel = reinterpret_cast<Panel*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (panel && panel->profiles) {
        auto& app = panel->app;
        if (message == WM_CLOSE || message == WM_KILLFOCUS) app.recordingShortcut = false;
        if (app.recordingShortcut && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) {
            if (wparam == VK_ESCAPE) {
                app.recordingShortcut = false;
                app.status.clear();
            } else if (wparam != VK_CONTROL && wparam != VK_SHIFT && wparam != VK_MENU &&
                       wparam != VK_LWIN && wparam != VK_RWIN) {
                unsigned modifiers{};
                if (GetKeyState(VK_CONTROL) < 0) modifiers |= MOD_CONTROL;
                if (GetKeyState(VK_MENU) < 0) modifiers |= MOD_ALT;
                if (GetKeyState(VK_SHIFT) < 0) modifiers |= MOD_SHIFT;
                if (!(GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0))
                    app.recordShortcut({modifiers, static_cast<unsigned>(wparam)});
            }
            return 0;
        }
    }
    if (message == WM_CLOSE) { ShowWindow(window, SW_HIDE); return 0; }
    if (message == WM_SIZE && panel) panel->resized = true;
    if (message == WM_DPICHANGED) {
        const auto& bounds = *reinterpret_cast<RECT*>(lparam);
        SetWindowPos(window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    if (message == WM_NCHITTEST && panel) {
        POINT position{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &position);
        RECT bounds{};
        GetClientRect(window, &bounds);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        const auto right = bounds.right - MulDiv(titleButtonWidth, dpi, 96) - 1;
        return position.y >= 0 && position.y < MulDiv(titleHeight, dpi, 96) && position.x >= 0 && position.x < right
            ? HTCAPTION : HTCLIENT;
    }
    if (panel && panel->context) {
        const CurrentContext current(panel->context);
        if (ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) return 1;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK windowProc(HWND window, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (app && app->taskbarCreated && msg == app->taskbarCreated) {
        app->addTray(window);
        if (!app->trayAdded) app->show(window);
        return 0;
    }
    // Process the countdown even while the window is minimized or in Win32's move loop.
    switch (msg) {
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        RECT client{};
        GetClientRect(window, &client);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        const auto right = client.right - MulDiv(3 * titleButtonWidth, dpi, 96) - 1;
        if (point.x >= 0 && point.x < right && point.y >= 0 && point.y < MulDiv(titleHeight, dpi, 96))
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_EXITSIZEMOVE:
        if (app) app->rememberPosition(window);
        break;
    case WM_TIMER:
        if (app && wparam == 1) app->checkTimer();
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_DEVICECHANGE:
        if (app) app->topologyChanged = true;
        break;
    case WM_DPICHANGED: {
        const auto& suggested = *reinterpret_cast<RECT*>(lparam);
        SetWindowPos(window, nullptr, suggested.left, suggested.top,
                     suggested.right - suggested.left, suggested.bottom - suggested.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SIZE:
        if (app && wparam != SIZE_MINIMIZED) app->resized = true;
        return 0;
    case WM_COPYDATA: {
        if (!app || !lparam) return 0;
        const auto& packet = *reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (packet.dwData != commandMessage || !packet.lpData || packet.cbData < sizeof(wchar_t) ||
            packet.cbData > 65536 || packet.cbData % sizeof(wchar_t) != 0) return 0;
        const auto* command = static_cast<const wchar_t*>(packet.lpData);
        if (command[packet.cbData / sizeof(wchar_t) - 1] != L'\0') return 0;
        app->status.clear();
        const auto result = runCommandLine(app->backend, app->trial, app->settings, command, app->status);
        if (!app->trial.pending() && (result == CommandResult::Success || result == CommandResult::Failed))
            app->refresh();
        return 1 + static_cast<LRESULT>(result);
    }
    case WM_HOTKEY:
        if (app && wparam >= hotkeyBase && wparam < hotkeyBase + app->registered.size()) {
            const auto key = app->registered[wparam - hotkeyBase];
            const Shortcut sent{static_cast<unsigned>(LOWORD(lparam)) & ~static_cast<unsigned>(MOD_NOREPEAT),
                                HIWORD(lparam)};
            if (app->recordingShortcut) {
                if (key && key == sent) app->recordShortcut(key);
                return 0;
            }
            if (key && key == sent) {
                const auto found = std::ranges::find(app->settings.profiles, key, &Profile::shortcut);
                if (found != app->settings.profiles.end())
                    app->applyProfile(window, static_cast<size_t>(found - app->settings.profiles.begin()));
            }
        }
        return 0;
    case trayMessage:
        if (app) {
            const auto event = app->trayV4 ? LOWORD(lparam) : lparam;
            if (event == WM_CONTEXTMENU || (!app->trayV4 && event == WM_RBUTTONUP)) app->trayMenu(window);
            else if (event == NIN_SELECT || event == NIN_KEYSELECT || event == WM_LBUTTONDBLCLK)
                app->show(window);
        }
        return 0;
    case WM_CLOSE:
        if (app && app->settings.closeToTray && app->trayAdded) {
            if (app->trial.pending()) {
                auto result = app->trial.revert();
                app->status = result.empty() ? "已恢复原显示设置" : "恢复失败：" + result;
                app->refresh();
                if (!result.empty()) return 0;
            }
            app->settingsPanel.close();
            app->profilesPanel.close();
            ShowWindow(window, SW_HIDE);
            return 0;
        }
        PostQuitMessage(0);
        return 0;
    case trayExit:
        PostQuitMessage(0);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    if (app && app->mainContext) {
        const CurrentContext current(app->mainContext);
        if (ImGui_ImplWin32_WndProcHandler(window, msg, wparam, lparam)) return 1;
    }
    return DefWindowProcW(window, msg, wparam, lparam);
}

void loadFont()
{
    wchar_t directory[MAX_PATH]{};
    const auto length = GetWindowsDirectoryW(directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;
    const auto fonts = std::filesystem::path(directory) / L"Fonts";
    for (const auto* filename : {L"msyh.ttc", L"msjh.ttc", L"simsun.ttc"}) {
        const auto path = fonts / filename;
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
            ImGui::GetIO().Fonts->AddFontFromFileTTF(utf8(path.wstring()).c_str(), 17.0f)) return;
    }
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int show)
{
    if (arguments && std::wstring_view(arguments).starts_with(L"--display-recovery")) {
        WindowsDisplay backend;
        if (const auto result = runRecoveryWorker(backend)) return *result;
    }
    const bool portableReady = preparePortableFiles(programDirectory());
    // One writer per Windows session. The handle stays open until this process exits.
    HANDLE session = CreateMutexW(nullptr, FALSE, L"Local\\ResScalePro.DisplayChanges");
    if (!session) return 1;
    const bool commandLine = arguments && *arguments;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(session);
        HWND previous{};
        for (int attempt = 0; attempt < 10 && !previous; ++attempt) {
            previous = FindWindowW(L"ResScaleProWindow", nullptr);
            if (!previous) Sleep(30);
        }
        if (!commandLine) {
            if (previous) PostMessageW(previous, trayMessage, 0, NIN_SELECT);
            return 0;
        }
        const std::wstring command = GetCommandLineW();
        COPYDATASTRUCT data{commandMessage, static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)),
                            const_cast<wchar_t*>(command.c_str())};
        DWORD_PTR result{};
        if (!previous || !SendMessageTimeoutW(previous, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                                              SMTO_ABORTIFHUNG, 15000, &result) || result == 0)
            return static_cast<int>(CommandResult::Failed);
        return static_cast<int>(result - 1);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    App app(session);
    app.settings = readPreferences(app.path, app.status);
    if (commandLine) {
        if (!app.status.empty()) return static_cast<int>(CommandResult::Failed);
        return static_cast<int>(runCommandLine(app.backend, app.trial, app.settings, GetCommandLineW(), app.status));
    }
    if (!app.status.empty()) {
        std::error_code error;
        app.readOnlyPreferences = std::filesystem::exists(app.path, error) || static_cast<bool>(error);
    }
    if (app.status.empty() && !portableReady) app.status = "无法初始化便携文件，请检查程序目录是否可写";
    std::snprintf(app.executableName.data(), app.executableName.size(), "%s", app.settings.rule.executable.c_str());
    app.ruleApply = app.settings.rule.apply;
    app.ruleRestore = app.settings.rule.restore;
    loadLanguages(programDirectory() / L"lang");
    app.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    app.refresh();
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = windowProc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(RESCALE_ICON));
    type.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(RESCALE_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    type.lpszClassName = L"ResScaleProWindow";
    if (!RegisterClassExW(&type)) return 1;
    const auto dpi = static_cast<int>(GetDpiForSystem());
    const auto initial = positionWindow(app.settings.position, MulDiv(windowWidth, dpi, 96), MulDiv(windowHeight, dpi, 96));
    HWND window = CreateWindowW(type.lpszClassName, windowTitle, WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
        initial.left, initial.top, MulDiv(windowWidth, dpi, 96), MulDiv(windowHeight, dpi, 96),
        nullptr, nullptr, instance, &app);
    if (window) {
        const auto ownDpi = static_cast<int>(GetDpiForWindow(window));
        if (ownDpi != dpi) {
            const auto width = MulDiv(windowWidth, ownDpi, 96);
            const auto height = MulDiv(windowHeight, ownDpi, 96);
            const auto bounds = positionWindow(app.settings.position, width, height);
            SetWindowPos(window, nullptr, bounds.left, bounds.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    Graphics graphics;
    if (!window || !graphics.create(window) || !SetTimer(window, 1, 200, nullptr)) {
        MessageBoxW(window, utf16(app.tr("无法初始化 ResScale Pro。")).c_str(), windowTitle, MB_OK | MB_ICONERROR);
        if (window) DestroyWindow(window);
        return 1;
    }

    IMGUI_CHECKVERSION();
    app.mainContext = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    loadFont();
    prepareStyle();
    auto& style = ImGui::GetStyle();
    const auto baseStyle = style;
    UINT lastDpi{};
    ImGui_ImplWin32_Init(window);
    ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());

    if (type.hIconSm) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(type.hIconSm));
    app.addTray(window);
    app.hotkeys(window);
    ShowWindow(window, show);
    int exitCode = 0;
    for (bool running = true; running; ) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;
        app.checkTimer();
        app.checkAutomation();
        if (app.topologyChanged && !app.trial.pending()) {
            app.topologyChanged = false;
            app.refresh();
        }
        if (IsIconic(window) || !IsWindowVisible(window)) { WaitMessage(); continue; }
        if (app.resized) {
            app.resized = false;
            if (!graphics.resize()) { exitCode = 1; break; }
        }
        const auto currentDpi = GetDpiForWindow(window);
        if (currentDpi != lastDpi) {
            lastDpi = currentDpi;
            const auto factor = static_cast<float>(currentDpi) / 96.0f;
            style = baseStyle;
            style.ScaleAllSizes(factor);
            style.FontScaleDpi = factor;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        setPalette(app.settings.dark);
        app.draw(window);
        ImGui::Render();
        const auto result = graphics.present();
        if (FAILED(result)) { exitCode = 1; break; }
        app.settingsPanel.render();
        app.profilesPanel.render();
        if (result == DXGI_STATUS_OCCLUDED) Sleep(50);
    }

    if (app.trial.pending()) {
        const auto result = app.trial.revert();
        if (!result.empty())
            MessageBoxW(window, utf16(app.tr("无法完整恢复原显示设置。")).c_str(), windowTitle, MB_OK | MB_ICONERROR);
    }
    if (app.positionDirty) app.rememberPosition(window);
    app.settingsPanel.destroy();
    app.profilesPanel.destroy();
    if (app.activeProcess) CloseHandle(app.activeProcess);
    app.removeTray(window);
    for (size_t slot = 0; slot < app.registered.size(); ++slot)
        if (app.registered[slot]) UnregisterHotKey(window, hotkeyBase + static_cast<int>(slot));
    KillTimer(window, 1);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    app.mainContext = nullptr;
    DestroyWindow(window);
    UnregisterClassW(type.lpszClassName, instance);
    return exitCode;
}
