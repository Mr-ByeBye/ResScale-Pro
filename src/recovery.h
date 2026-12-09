#pragma once

#include "display.h"
#include <windows.h>

class RecoveryProcess final : public DisplayRecovery {
public:
    explicit RecoveryProcess(HANDLE session) : session_(session) {}
    ~RecoveryProcess() override;
    RecoveryProcess(const RecoveryProcess&) = delete;
    RecoveryProcess& operator=(const RecoveryProcess&) = delete;
    bool arm(const std::vector<DisplayChange>& snapshot) override;
    void disarm() override;

private:
    HANDLE session_;
    HANDLE stop_{};
};

// Returns a process exit code only for the internal worker command.
std::optional<int> runRecoveryWorker(DisplayBackend&);
