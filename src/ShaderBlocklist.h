#pragma once
#include "ShaderHunterProtocol.h"
#include <windows.h>
#include <charconv>
#include <compare>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

namespace syberia::hunter {
struct BlockedShader {
    uint32_t stage{};
    uint64_t hash{};
    uint32_t byteSize{};
    auto operator<=>(const BlockedShader&) const = default;
};
using Blocklist = std::set<BlockedShader>;

inline bool ReadBlocklist(const std::filesystem::path& path, Blocklist& result, std::string& error) {
    std::ifstream input(path);
    if (!input) {
        std::error_code code;
        if (!std::filesystem::exists(path, code) && !code) { result.clear(); return true; }
        error = "Cannot read shader blocklist"; return false;
    }
    Blocklist parsed;
    std::string line;
    unsigned lineNumber{};
    while (std::getline(input, line)) {
        if (++lineNumber > 4096) { error = "Shader blocklist is too large"; return false; }
        line = line.substr(0, line.find('#'));
        std::istringstream fields(line);
        std::string stage, hash, size, extra;
        if (!(fields >> stage)) continue;
        BlockedShader key{StageCount};
        for (uint32_t i = 0; i < StageCount; ++i) if (stage == StageName(i)) key.stage = i;
        bool valid = bool(fields >> hash >> size) && !(fields >> extra) && key.stage < StageCount && hash.size() == 16;
        if (valid) {
            auto h = std::from_chars(hash.data(), hash.data() + hash.size(), key.hash, 16);
            auto s = std::from_chars(size.data(), size.data() + size.size(), key.byteSize);
            valid = h.ec == std::errc{} && h.ptr == hash.data() + hash.size() && key.hash &&
                s.ec == std::errc{} && s.ptr == size.data() + size.size() && key.byteSize && key.byteSize <= 8 * 1024 * 1024;
        }
        if (!valid) { error = "Invalid shader blocklist line " + std::to_string(lineNumber); return false; }
        parsed.insert(key);
    }
    if (input.bad()) { error = "Shader blocklist read failed"; return false; }
    result = std::move(parsed); return true;
}

inline bool WriteBlocklist(const std::filesystem::path& path, const Blocklist& entries, std::string& error) {
    auto temporary = path; temporary += L".tmp";
    std::ofstream output(temporary, std::ios::trunc);
    output << "# Exact DXBC: stage FNV1a64 byte-size. No session IDs or pointers.\n";
    for (const auto& key : entries) {
        if (key.stage >= StageCount || !key.hash || !key.byteSize || key.byteSize > 8 * 1024 * 1024) {
            error = "Cannot save a session-only shader identity"; return false;
        }
        char line[96]{};
        sprintf_s(line, "%s %016llx %u\n", StageName(key.stage), key.hash, key.byteSize);
        output << line;
    }
    output.close();
    if (!output || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "Cannot replace shader blocklist"; return false;
    }
    return true;
}
}
