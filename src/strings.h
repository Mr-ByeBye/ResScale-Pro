#pragma once

#include <filesystem>
#include <string>
#include <vector>

struct LanguagePack {
    std::string id, name;
    std::vector<std::pair<std::string, std::string>> labels;
    std::vector<std::pair<std::string, std::string>> statuses;
};

void loadLanguages(const std::filesystem::path&);
const std::vector<LanguagePack>& languages();
const char* translate(const std::string& id, const char* text);
std::string translateStatus(const std::string& id, std::string text);
std::string formatCount(const std::string& id, const char* key, const char* fallback, size_t count);
