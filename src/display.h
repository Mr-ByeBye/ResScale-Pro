#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

struct Mode {
    unsigned width{}, height{}, hz{};
    bool operator==(const Mode&) const = default;
};

struct Target {
    std::wstring device;
    std::wstring identity;
    bool operator==(const Target&) const = default;
};

struct Placement {
    long x{}, y{};
    bool primary{};
    bool operator==(const Placement&) const = default;
};

struct Display {
    Target target;
    std::wstring label;
    bool primary{};
    Mode current;
    std::vector<Mode> modes;
    std::optional<int> scale;
    std::vector<int> scales;
    Placement placement;
};

struct DisplayChange {
    Target target;
    std::optional<Mode> mode;
    std::optional<int> scale;
    std::optional<Placement> placement;
};

enum class LayoutAction { Validate, Apply };

class DisplayBackend {
public:
    virtual ~DisplayBackend() = default;
    virtual std::vector<Display> read() = 0;
    virtual std::string testMode(const Target&, Mode) = 0;
    virtual std::string setMode(const Target&, Mode) = 0;
    virtual std::string setScale(const Target&, int) = 0;
    virtual std::string setLayout(const std::vector<DisplayChange>&, LayoutAction) = 0;
};

std::string restoreDisplays(DisplayBackend&, const std::vector<DisplayChange>&);

class DisplayRecovery {
public:
    virtual ~DisplayRecovery() = default;
    virtual bool arm(const std::vector<DisplayChange>& snapshot) = 0;
    virtual void disarm() = 0;
};

class DisplayTrial {
public:
    using Clock = std::chrono::steady_clock;
    explicit DisplayTrial(DisplayBackend& backend, DisplayRecovery* recovery = nullptr)
        : backend_(backend), recovery_(recovery) {}
    DisplayTrial(const DisplayTrial&) = delete;
    DisplayTrial& operator=(const DisplayTrial&) = delete;
    ~DisplayTrial();

    std::string start(const std::vector<DisplayChange>& requests, Clock::time_point now);
    std::string keep(Clock::time_point now);
    std::string revert();
    std::optional<std::string> tick(Clock::time_point now);
    bool pending() const { return !snapshot_.empty(); }
    Clock::time_point deadline() const { return deadline_; }

private:
    DisplayBackend& backend_;
    DisplayRecovery* recovery_;
    std::vector<DisplayChange> snapshot_;
    std::vector<DisplayChange> desired_;

    std::vector<DisplayChange> newLayout_;

    Clock::time_point deadline_{};
};
