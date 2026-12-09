#include "strings.h"
#include "profiles.h"
#include "resource_ids.h"
#include <windows.h>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace {
std::vector<LanguagePack> catalog;

LanguagePack* findPack(const std::string& id)
{
    const auto pack = std::ranges::find(catalog, id, &LanguagePack::id);
    return pack == catalog.end() ? nullptr : &*pack;
}

void readPack(std::istream& file, std::string id)
{
    auto* previous = findPack(id);
    LanguagePack pack = previous ? *previous : LanguagePack{id, id};
    const auto upsert = [](auto& table, std::string key, std::string value) {
        if (value.empty()) return;
        const auto found = std::ranges::find_if(table, [&key](const auto& entry) { return entry.first == key; });
        if (found == table.end()) table.emplace_back(std::move(key), std::move(value));
        else found->second = std::move(value);
    };
    std::string line;
    bool first = true;
    while (std::getline(file, line)) {
        if (first && line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        first = false;
        if (line.ends_with('\r')) line.pop_back();
        if (line.empty() || line.front() == '#' || line.front() == ';') continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos || equals == 0) continue;
        auto key = line.substr(0, equals);
        auto value = line.substr(equals + 1);
        if (key == "name" && !value.empty()) pack.name = std::move(value);
        else if (key.starts_with("status.") && key.size() > 7)
            upsert(pack.statuses, key.substr(7), std::move(value));
        else upsert(pack.labels, std::move(key), std::move(value));
    }
    if (!file.eof()) return;
    std::ranges::stable_sort(pack.statuses, [](const auto& a, const auto& b) {
        return a.first.size() > b.first.size();
    });
    if (previous) *previous = std::move(pack);
    else catalog.push_back(std::move(pack));
}
}

void loadLanguages(const std::filesystem::path& directory)
{
    catalog.clear();
    const auto module = GetModuleHandleW(nullptr);
    struct BuiltinLanguage { const char* id; WORD resource; };
    constexpr BuiltinLanguage builtins[]{{"zh-cn", LANG_ZH_CN}, {"zh-tw", LANG_ZH_TW}, {"en", LANG_EN}};
    for (const auto& language : builtins) {
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(language.resource), RT_RCDATA);
        if (!resource) continue;
        const auto data = LoadResource(module, resource);
        const auto* bytes = data ? static_cast<const char*>(LockResource(data)) : nullptr;
        if (!bytes) continue;
        std::istringstream file(std::string(bytes, SizeofResource(module, resource)));
        readPack(file, language.id);
    }
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        if (_wcsicmp(it->path().extension().c_str(), L".ini") != 0) continue;
        std::error_code metadataError;
        if (!it->is_regular_file(metadataError) || it->file_size(metadataError) > 65536 || metadataError) continue;
        std::ifstream file(it->path(), std::ios::binary);
        if (file) readPack(file, utf8(it->path().stem().wstring()));
    }
    if (!findPack("zh-cn")) catalog.push_back({"zh-cn", "简体中文"});
    std::ranges::sort(catalog, {}, &LanguagePack::id);
}

const std::vector<LanguagePack>& languages() { return catalog; }

const char* translate(const std::string& id, const char* text)
{
    const auto* pack = findPack(id);
    if (!pack) return text;
    const auto label = std::ranges::find_if(pack->labels, [text](const auto& entry) { return entry.first == text; });
    return label == pack->labels.end() || label->second.empty() ? text : label->second.c_str();
}

std::string translateStatus(const std::string& id, std::string text)
{
    const auto* pack = findPack(id);
    if (!pack || pack->statuses.empty()) return text;
    std::string result;
    for (size_t offset = 0; offset < text.size();) {
        const auto remaining = std::string_view(text).substr(offset);
        const auto entry = std::ranges::find_if(pack->statuses, [remaining](const auto& entry) {
            return remaining.starts_with(entry.first);
        });
        if (entry == pack->statuses.end()) result += text[offset++];
        else {
            result += entry->second;
            offset += entry->first.size();
        }
    }
    return result;
}

std::string formatCount(const std::string& id, const char* key, const char* fallback, size_t count)
{
    const auto* value = translate(id, key);
    auto result = std::string_view(value) == key ? std::string(fallback) : std::string(value);
    const auto number = std::to_string(count);
    for (size_t pos = 0; (pos = result.find("{n}", pos)) != std::string::npos; pos += number.size())
        result.replace(pos, 3, number);
    return result;
}
