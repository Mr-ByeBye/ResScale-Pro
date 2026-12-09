#pragma once
#include "profiles.h"

enum class CommandResult { Success = 0, Usage = 2, Missing = 3, Unconfirmed = 4, Failed = 5 };

void rememberDisplays(Preferences&, const std::vector<Display>&);
const Profile* findProfile(const Preferences&, const std::string&);
bool mayApplySilently(const std::vector<Display>&, const Preferences&, const std::vector<DisplayChange>&);
CommandResult runSilent(DisplayBackend&, DisplayTrial&, const Preferences&,
                        const std::vector<DisplayChange>&, std::string&);
CommandResult runCommandLine(DisplayBackend&, DisplayTrial&, const Preferences&,
                            const wchar_t*, std::string&);
