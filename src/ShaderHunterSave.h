#pragma once
#include "ShaderBlocklist.h"
#include <string_view>

namespace syberia::hunter {
inline bool FlagNumber(std::string_view header, std::string_view field, uint64_t& number) {
    auto position = header.find(std::string("\"") + std::string(field) + "\":");
    if (position == std::string_view::npos) return false;
    auto first = header.data() + position + field.size() + 3;
    auto parsed = std::from_chars(first, header.data() + header.size(), number);
    return parsed.ec == std::errc{} && parsed.ptr != first && parsed.ptr < header.data() + header.size() && (*parsed.ptr == ',' || *parsed.ptr == '}');
}

inline bool SaveFlagged(const std::filesystem::path& root, const Shared* shared, size_t& saved, std::string& error) {
    if (!shared || shared->magic != Magic || shared->version != Version || !shared->startedTick) {
        error = "This session uses the older hunter. Use the startup-capture launch for stable shader hashes."; return false;
    }
    Blocklist next;
    if (!ReadBlocklist(root / L"ShaderBlocklist.txt", next, error)) return false;
    auto initial = next.size();
    auto directory = root / (L"SyberiaShaderHunter-" + std::to_wstring(shared->gamePid));
    std::error_code code;
    bool found{};
    for (std::filesystem::directory_iterator it(directory, code), end; !code && it != end; it.increment(code)) {
        auto filename = it->path().filename().string();
        if (!filename.starts_with("flag-") || it->path().extension() != L".json") continue;
        char prefix[512]{};
        std::ifstream file(it->path(), std::ios::binary); file.read(prefix, sizeof(prefix) - 1);
        std::string_view header(prefix, size_t(file.gcount()));
        uint64_t pid{}, started{}, id{};
        if (!FlagNumber(header, "gamePid", pid) || !FlagNumber(header, "startedTick", started) ||
            !FlagNumber(header, "flaggedId", id) || pid != shared->gamePid || started != shared->startedTick) continue;
        if (!id || id > shared->count.load(std::memory_order_acquire) || id > Capacity) { error = "Invalid flagged shader ID"; return false; }
        const auto& entry = shared->entries[id - 1];
        if (entry.id != id || !entry.hash || !entry.byteSize || entry.stage >= StageCount) {
            error = "Flagged shader " + std::to_string(id) + " has no bytecode hash. Capture it from startup before saving."; return false;
        }
        next.insert({entry.stage, entry.hash, entry.byteSize}); found = true;
    }
    if (code) { error = "Cannot read flagged shader records"; return false; }
    if (!found) { error = "No flags from this session have been saved yet"; return false; }
    if (!WriteBlocklist(root / L"ShaderBlocklist.txt", next, error)) return false;
    saved = next.size() - initial;
    return true;
}
}
