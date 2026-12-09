#pragma once
#include "display.h"

class WindowsDisplay final : public DisplayBackend {
public:
    std::vector<Display> read() override;
    std::string testMode(const Target&, Mode) override;
    std::string setMode(const Target&, Mode) override;
    std::string setScale(const Target&, int) override;
    std::string setLayout(const std::vector<DisplayChange>&, LayoutAction) override;
};
