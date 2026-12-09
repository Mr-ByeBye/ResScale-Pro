#include "display.h"

#include <algorithm>

namespace {
const Display* findDisplay(const std::vector<Display>& displays, const Target& target)
{
    const auto match = std::ranges::find(displays, target, &Display::target);
    return match == displays.end() ? nullptr : &*match;
}

std::string verify(const std::vector<Display>& displays, const DisplayChange& expected)
{
    const auto* actual = findDisplay(displays, expected.target);
    if (!actual) return "目标显示器已断开或身份已变化";
    if (expected.mode && actual->current != *expected.mode) return "读回的分辨率或刷新率与请求不符";
    if (expected.scale && actual->scale != expected.scale) return "读回的缩放比例与请求不符";
    if (expected.placement && actual->placement != *expected.placement) return "读回的显示器排列与请求不符";
    return {};
}

std::vector<DisplayChange> rebindSnapshot(const std::vector<Display>& active,
                                          const std::vector<DisplayChange>& snapshot)
{
    auto bound = snapshot;
    for (auto& change : bound) {
        const auto sameMonitor = [&](const auto& display) {
            return !change.target.identity.empty() && change.target.identity == display.target.identity;
        };
        if (std::ranges::count_if(active, sameMonitor) == 1)
            change.target = std::ranges::find_if(active, sameMonitor)->target;
    }
    return bound;
}
}

std::string restoreDisplays(DisplayBackend& backend, const std::vector<DisplayChange>& snapshot)
{
    std::string errors;
    const auto append = [&errors](const std::string& error) {
        if (error.empty()) return;
        if (!errors.empty()) errors += "；";
        errors += error;
    };

    auto active = backend.read();
    auto bound = rebindSnapshot(active, snapshot);
    for (auto it = bound.rbegin(); it != bound.rend(); ++it) {
        const auto* current = findDisplay(active, it->target);
        if (current && it->mode && current->current != *it->mode)
            append(backend.setMode(it->target, *it->mode));
    }

    active = backend.read();
    bound = rebindSnapshot(active, snapshot);
    std::vector<DisplayChange> layout;
    bool changedLayout{};
    for (const auto& entry : bound) {
        if (!entry.placement) continue;
        layout.push_back({entry.target, std::nullopt, std::nullopt, entry.placement});
        const auto* current = findDisplay(active, entry.target);
        changedLayout |= !current || current->placement != *entry.placement;
    }
    if (changedLayout) {
        if (layout.size() == active.size()) append(backend.setLayout(layout, LayoutAction::Apply));
        else append("显示器连接状态已变化，无法恢复原排列");
    }

    active = backend.read();
    bound = rebindSnapshot(active, snapshot);
    for (auto it = bound.rbegin(); it != bound.rend(); ++it) {
        const auto* current = findDisplay(active, it->target);
        if (current && it->scale && current->scale != it->scale)
            append(backend.setScale(it->target, *it->scale));
    }

    active = backend.read();
    for (const auto& original : rebindSnapshot(active, snapshot)) append(verify(active, original));
    return errors;
}

DisplayTrial::~DisplayTrial()
{
    if (pending()) revert();
}

std::string DisplayTrial::start(const std::vector<DisplayChange>& requests, Clock::time_point now)
{
    if (pending()) return "请先确认或恢复上一次切换";
    const auto displays = backend_.read();
    std::vector<DisplayChange> desired, originals, newLayout;
    bool layoutChanged{};
    std::vector<Target> seen;
    for (auto request : requests) {
        if (std::ranges::find(seen, request.target) != seen.end()) return "请求包含重复显示器";
        seen.push_back(request.target);
        const auto* display = findDisplay(displays, request.target);
        if (!display || request.target.identity.empty()) return "无法确认目标显示器身份";
        if (request.mode && std::ranges::find(display->modes, *request.mode) == display->modes.end())
            return "目标显示器不支持该分辨率和刷新率组合";
        if (request.scale && (!display->scale ||
            std::ranges::find(display->scales, *request.scale) == display->scales.end()))
            return "目标显示器不支持该缩放比例";
        if (request.placement) {
            layoutChanged |= display->placement != *request.placement;
            newLayout.push_back({request.target, request.mode, std::nullopt, request.placement});
        }
        if (request.mode == display->current) request.mode.reset();
        if (request.scale == display->scale) request.scale.reset();
        if (!request.mode && !request.scale) continue;
        if (request.mode) {
            auto error = backend_.testMode(request.target, *request.mode);
            if (!error.empty()) return error;
        }
        desired.push_back(request);
    }

    if (!newLayout.empty()) {
        if (newLayout.size() != displays.size()) return "多屏方案需要相同的活动显示器";
        if (layoutChanged) {
            auto error = backend_.setLayout(newLayout, LayoutAction::Validate);
            if (!error.empty()) return error;
        }
    }
    if (desired.empty() && !layoutChanged) return {};

    // A mode change can move neighbouring displays. Include their positions when every
    // active monitor has a known identity, so both the UI and the crash worker can restore them.
    const auto changesModes = std::ranges::any_of(desired, [](const auto& change) { return change.mode.has_value(); });
    const bool snapshotLayout = (changesModes || layoutChanged || !newLayout.empty()) &&
        std::ranges::all_of(displays, [](const auto& display) { return !display.target.identity.empty(); });
    for (const auto& display : displays) {
        const auto planned = std::ranges::find(desired, display.target, &DisplayChange::target);
        if (planned == desired.end() && !snapshotLayout) continue;
        const bool captureMode = snapshotLayout || planned->mode.has_value();
        const bool captureScale = snapshotLayout || planned->scale.has_value();
        originals.push_back({display.target, captureMode ? std::optional{display.current} : std::nullopt,
            captureScale ? display.scale : std::nullopt,
            snapshotLayout ? std::optional{display.placement} : std::nullopt});
    }
    if (recovery_ && !recovery_->arm(originals)) return "无法启动显示恢复进程";
    snapshot_ = std::move(originals);
    newLayout_ = std::move(newLayout);
    const auto fail = [this](std::string error) {
        auto recovery = revert();
        return error + (recovery.empty() ? "。已恢复原设置。" : "。恢复失败：" + recovery);
    };
    for (const auto& change : desired) {
        if (!change.mode) continue;
        auto error = backend_.setMode(change.target, *change.mode);
        if (!error.empty()) return fail(error);
    }
    if (!newLayout_.empty()) {
        const auto current = backend_.read();
        const bool requiresLayout = std::ranges::any_of(newLayout_, [&](const auto& change) {
            const auto* display = findDisplay(current, change.target);
            return !display || display->placement != *change.placement;
        });
        if (requiresLayout) {
            auto error = backend_.setLayout(newLayout_, LayoutAction::Apply);
            if (!error.empty()) return fail(error);
        }
    }
    for (const auto& change : desired) {
        if (!change.scale) continue;
        auto error = backend_.setScale(change.target, *change.scale);
        if (!error.empty()) return fail(error);
    }
    const auto actual = backend_.read();
    for (const auto& change : desired) {
        auto error = verify(actual, change);
        if (!error.empty()) return fail(error);
    }
    for (const auto& change : newLayout_) {
        auto error = verify(actual, change);
        if (!error.empty()) return fail(error);
    }
    desired_ = std::move(desired);
    deadline_ = std::max(now, Clock::now()) + std::chrono::seconds(15);
    return {};
}

std::string DisplayTrial::keep(Clock::time_point now)
{
    if (!pending()) return "没有待确认的切换";
    if (auto expired = tick(now)) return *expired;
    const auto actual = backend_.read();
    std::string error;
    for (const auto& change : desired_) {
        error = verify(actual, change);
        if (!error.empty()) break;
    }
    if (error.empty()) {
        for (const auto& change : newLayout_) {
            error = verify(actual, change);
            if (!error.empty()) break;
        }
    }
    if (!error.empty()) {
        auto recovery = revert();
        return error + (recovery.empty() ? "。已恢复原设置。" : "。恢复失败：" + recovery);
    }
    if (recovery_) recovery_->disarm();
    snapshot_.clear();
    desired_.clear();
    newLayout_.clear();
    deadline_ = {};
    return {};
}

std::string DisplayTrial::revert()
{
    deadline_ = {};
    auto errors = restoreDisplays(backend_, snapshot_);
    if (recovery_) recovery_->disarm();
    snapshot_.clear();
    desired_.clear();
    newLayout_.clear();
    return errors;
}

std::optional<std::string> DisplayTrial::tick(Clock::time_point now)
{
    if (!pending() || deadline_ == Clock::time_point{} || now < deadline_) return std::nullopt;
    auto error = revert();
    return error.empty() ? "确认超时，已恢复原设置" : "确认超时，恢复失败：" + error;
}
