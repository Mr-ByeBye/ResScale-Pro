#include "windows_display.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <map>
#include <tuple>

namespace {
constexpr std::array scaleValues{100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};
// These per-source DPI request types are used by the legacy app and are not public SDK APIs.
constexpr auto dpiGet = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
constexpr auto dpiSet = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4);
struct DpiInfo {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 minimum, current, maximum;
};
struct DpiChange {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 relative;
};
struct Source {
    LUID adapter;
    UINT32 id;
    std::vector<std::wstring> monitors;
    std::wstring label;
    bool complete{true};
};

struct DisplayConfig {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
};

std::optional<DisplayConfig> readConfig()
{
    DisplayConfig result;
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 pathCount{}, modeCount{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
            return std::nullopt;
        result.paths.resize(pathCount);
        result.modes.resize(modeCount);
        const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, result.paths.data(),
                                               &modeCount, result.modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        if (status != ERROR_SUCCESS) return std::nullopt;
        result.paths.resize(pathCount);
        result.modes.resize(modeCount);
        return result;
    }
    return std::nullopt;
}

std::wstring sourceName(const DISPLAYCONFIG_PATH_INFO& path)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME request{};
    request.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(request),
                      path.sourceInfo.adapterId, path.sourceInfo.id};
    if (DisplayConfigGetDeviceInfo(&request.header) != ERROR_SUCCESS) return {};
    return request.viewGdiDeviceName;
}

std::map<std::wstring, Source> sources(const DisplayConfig& config)
{
    std::map<std::wstring, Source> result;
    for (const auto& path : config.paths) {
        const auto name = sourceName(path);
        if (name.empty()) continue;
        auto& source = result[name];
        source.adapter = path.sourceInfo.adapterId;
        source.id = path.sourceInfo.id;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                         path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS || !target.monitorDevicePath[0]) {
            source.complete = false;
            continue;
        }
        source.monitors.emplace_back(target.monitorDevicePath);
        if (target.monitorFriendlyDeviceName[0]) {
            if (!source.label.empty()) source.label += L" + ";
            source.label += target.monitorFriendlyDeviceName;
        }
    }
    for (auto& [name, source] : result) std::ranges::sort(source.monitors);
    return result;
}

std::map<std::wstring, Source> sources()
{
    const auto config = readConfig();
    return config ? sources(*config) : std::map<std::wstring, Source>{};
}

std::wstring identity(const Source& source)
{
    if (!source.complete) return {};
    std::wstring value;
    for (const auto& path : source.monitors) value += path + L"\n";
    return value;
}

std::optional<Source> findSource(const Target& target)
{
    const auto active = sources();
    const auto source = active.find(target.device);
    if (source == active.end() || target.identity.empty() || identity(source->second) != target.identity)
        return std::nullopt;
    return source->second;
}

std::optional<DpiInfo> readDpi(const Source& source)
{
    DpiInfo dpi{{dpiGet, sizeof(DpiInfo), source.adapter, source.id}, 0, 0, 0};
    if (DisplayConfigGetDeviceInfo(&dpi.header) != ERROR_SUCCESS) return std::nullopt;
    constexpr auto last = static_cast<int>(scaleValues.size()) - 1;
    if (dpi.minimum > 0 || dpi.minimum < -last || dpi.maximum < 0 ||
        dpi.maximum > last + dpi.minimum || dpi.current < dpi.minimum || dpi.current > dpi.maximum)
        return std::nullopt;
    return dpi;
}

std::optional<DEVMODEW> readMode(const std::wstring& device, DWORD index)
{
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(device.c_str(), index, &mode)) return std::nullopt;
    mode.dmDriverExtra = 0;
    return mode;
}

Mode modeOf(const DEVMODEW& mode)
{
    return {mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency};
}

std::optional<DEVMODEW> matchingMode(const std::wstring& device, Mode requested)
{
    const auto current = readMode(device, ENUM_CURRENT_SETTINGS);
    if (!current) return std::nullopt;
    if (modeOf(*current) == requested) return current;
    for (DWORD index = 0; const auto mode = readMode(device, index); ++index) {
        if (modeOf(*mode) == requested && mode->dmBitsPerPel == current->dmBitsPerPel &&
            mode->dmDisplayOrientation == current->dmDisplayOrientation &&
            mode->dmDisplayFlags == current->dmDisplayFlags) return mode;
    }
    return std::nullopt;
}

std::string operationError(const Target& target, const char* operation, LONG status)
{
    std::string device;
    for (wchar_t character : target.device) device.push_back(static_cast<char>(character));
    return device + " " + operation + "（" + std::to_string(status) + "）";
}

std::string writeMode(const Target& target, Mode desired, DWORD flags)
{
    if (!findSource(target)) return "无法重新确认目标显示器身份";
    auto mode = matchingMode(target.device, desired);
    if (!mode) return "目标显示器模式已不可用";
    mode->dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS | DM_BITSPERPEL;
    const auto status = ChangeDisplaySettingsExW(target.device.c_str(), &*mode, nullptr, flags, nullptr);
    return status == DISP_CHANGE_SUCCESSFUL ? std::string{} : operationError(target, "切换显示模式失败", status);
}
}

std::vector<Display> WindowsDisplay::read()
{
    const auto active = sources();
    std::vector<Display> displays;
    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
             (device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)) continue;
        const auto current = readMode(device.DeviceName, ENUM_CURRENT_SETTINGS);
        if (!current) continue;

        Display display;
        display.target.device = device.DeviceName;
        display.label = device.DeviceName;
        display.current = modeOf(*current);
        display.primary = (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
        display.placement = {current->dmPosition.x, current->dmPosition.y, display.primary};
        const auto source = active.find(device.DeviceName);
        if (source != active.end()) {
            display.target.identity = identity(source->second);
            if (!source->second.label.empty()) display.label = source->second.label;
            if (const auto dpi = readDpi(source->second)) {
                display.scale = scaleValues[dpi->current - dpi->minimum];
                display.scales.assign(scaleValues.begin(), scaleValues.begin() + (dpi->maximum - dpi->minimum + 1));
            }
        }
        display.modes.push_back(display.current);
        for (DWORD modeIndex = 0; const auto mode = readMode(device.DeviceName, modeIndex); ++modeIndex) {
            if (mode->dmBitsPerPel == current->dmBitsPerPel &&
                mode->dmDisplayOrientation == current->dmDisplayOrientation &&
                mode->dmDisplayFlags == current->dmDisplayFlags) display.modes.push_back(modeOf(*mode));
        }
        std::ranges::sort(display.modes, [](Mode a, Mode b) {
            return std::tie(a.width, a.height, a.hz) < std::tie(b.width, b.height, b.hz);
        });
        display.modes.erase(std::unique(display.modes.begin(), display.modes.end()), display.modes.end());
        displays.push_back(std::move(display));
    }
    return displays;
}

std::string WindowsDisplay::testMode(const Target& target, Mode mode)
{
    return writeMode(target, mode, CDS_TEST);
}

std::string WindowsDisplay::setMode(const Target& target, Mode mode)
{
    return writeMode(target, mode, 0);
}

std::string WindowsDisplay::setScale(const Target& target, int value)
{
    const auto source = findSource(target);
    if (!source) return "无法重新确认目标显示器身份";
    const auto dpi = readDpi(*source);
    if (!dpi) return "无法读取目标显示器的 DPI";
    const auto index = static_cast<int>(std::ranges::find(scaleValues, value) - scaleValues.begin());
    const auto relative = index + dpi->minimum;
    if (index >= static_cast<int>(scaleValues.size()) || relative < dpi->minimum || relative > dpi->maximum)
        return "目标显示器不支持该缩放比例";
    if (relative == dpi->current) return {};
    DpiChange change{{dpiSet, sizeof(DpiChange), source->adapter, source->id}, relative};
    const auto status = DisplayConfigSetDeviceInfo(&change.header);
    return status == ERROR_SUCCESS ? std::string{} : operationError(target, "切换缩放失败", status);
}

std::string WindowsDisplay::setLayout(const std::vector<DisplayChange>& changes, LayoutAction action)
{
    auto config = readConfig();
    if (!config) return "无法读取显示器排列";
    const auto active = sources(*config);
    if (active.size() != changes.size()) return "多屏方案需要相同的活动显示器";

    size_t primaryCount{};
    bool modeChanges{};
    for (const auto& change : changes) {
        const auto found = active.find(change.target.device);
        if (found == active.end() || identity(found->second) != change.target.identity ||
            change.target.identity.empty() || !change.placement) return "多屏方案需要相同的活动显示器";
        const auto placement = *change.placement;
        if (placement.primary != (placement.x == 0 && placement.y == 0)) return "无效的主屏位置";
        if (placement.primary) ++primaryCount;
        if (action == LayoutAction::Validate && change.mode) {
            const auto current = readMode(change.target.device, ENUM_CURRENT_SETTINGS);
            if (!current) return "无法读取显示器排列";
            modeChanges |= modeOf(*current) != *change.mode;
        }
    }
    if (primaryCount != 1) return "无效的主屏位置";
    // Mode preflights use GDI. Validate the topology again against the new modes before applying it.
    if (modeChanges) return {};

    for (const auto& path : config->paths) {
        const auto name = sourceName(path);
        const auto found = std::ranges::find_if(changes, [&name](const auto& change) {
            return change.target.device == name;
        });
        const auto index = path.sourceInfo.modeInfoIdx;
        if (found == changes.end() || index >= config->modes.size() ||
            config->modes[index].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
            return "无法读取显示器排列";
        config->modes[index].sourceMode.position = {found->placement->x, found->placement->y};
    }

    constexpr UINT32 flags = SDC_USE_SUPPLIED_DISPLAY_CONFIG;
    const auto execute = [&](UINT32 options) {
        return SetDisplayConfig(static_cast<UINT32>(config->paths.size()), config->paths.data(),
            static_cast<UINT32>(config->modes.size()), config->modes.data(), options | flags);
    };
    auto status = execute(SDC_VALIDATE);
    if (status == ERROR_SUCCESS && action != LayoutAction::Validate)
        status = execute(SDC_APPLY);
    return status == ERROR_SUCCESS ? std::string{} : "无法切换显示器排列（" + std::to_string(status) + "）";
}
