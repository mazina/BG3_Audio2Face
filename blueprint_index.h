#pragma once
#include <future>
#include <set>
#include "vendor/lz4/lz4.h"

namespace BlueprintIndex {
namespace fs = std::filesystem;
using Folders = std::set<std::string>;

inline char Fold(char c) {
    if (c == '\\') return '/';
    return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c;
}

// All fixed path components are ASCII. Preserve the module folder's original UTF-8.
inline bool PathEquals(std::string_view path, std::string_view expected) {
    return path.size() == expected.size() &&
        std::equal(path.begin(), path.end(), expected.begin(),
            [](char a, char b) { return Fold(a) == b; });
}

template<class T> T Read(std::ifstream& stream) {
    T field{};
    stream.read(reinterpret_cast<char*>(&field), sizeof(field));
    return field;
}

// BG3 v15/v16 use LSLib FileEntry15; v18 uses FileEntry18.
// The first part's index covers every part, including solid archives.
template<class Visitor> uint8_t VisitEntries(const fs::path& path, Visitor visit) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    uint64_t size = static_cast<uint64_t>(file.tellg());
    if (size < 20) return 0;
    file.seekg(0);
    if (Read<uint32_t>(file) != 0x4b50534c) return 0; // includes raw continuation parts
    auto version = Read<uint32_t>(file);
    if (version != 15 && version != 16 && version != 18)
        throw std::runtime_error("Unsupported package version " + std::to_string(version));
    auto offset = Read<uint64_t>(file);
    auto listSize = Read<uint32_t>(file);
    if (offset > size || listSize < 8 || listSize > size-offset)
        throw std::runtime_error("Invalid package index bounds");
    Read<uint8_t>(file); // flags, followed by unsigned priority in v15/v16/v18
    const auto priority = Read<uint8_t>(file);
    file.seekg(offset);
    auto count = Read<uint32_t>(file);
    auto compressed = Read<uint32_t>(file);
    unsigned stride = version == 18 ? 272 : 296;
    constexpr unsigned limit = 128 * 1024 * 1024;
    if (compressed > listSize-8 || compressed > limit || count > limit/stride)
        throw std::runtime_error("Invalid package index size");
    if (!count) return priority;
    std::vector<char> input(compressed), entries(count*stride);
    file.read(input.data(), input.size());
    if (LZ4_decompress_safe(input.data(), entries.data(), int(compressed), int(entries.size())) != int(entries.size()))
        throw std::runtime_error("Invalid compressed package index");
    for (size_t pos = 0; pos < entries.size(); pos += stride) {
        const char* entry = entries.data()+pos;
        constexpr unsigned char deleted[] = {0xef,0xbe,0xad,0xde,0xef,0xbe};
        if (memcmp(entry+256, deleted, sizeof(deleted)) == 0) continue;
        auto length = strnlen(entry, 256);
        visit(std::string_view(entry,length));
    }
    return priority;
}

inline Folders Inspect(const fs::path& path) {
    Folders folders;
    bool supplies = false;
    VisitEntries(path,[&](std::string_view name) {
        auto length = name.size();
        constexpr std::string_view target = "public/shared/assets/blueprints/characters_common.lsbc";
        if (PathEquals(name, target)) supplies = true;
        if (length <= 14 || !PathEquals(name.substr(0,5), "mods/") ||
            !PathEquals(name.substr(length-9), "/meta.lsx")) return;
        auto folder = name.substr(5, length-14);
        if (folder.find_first_of("/\\") == std::string_view::npos) folders.emplace(folder);
    });
    return supplies ? folders : Folders{};
}

inline Folders Scan(const fs::path& directory) {
    Folders owners;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (_wcsicmp(entry.path().extension().c_str(), L".pak") != 0) continue;
        try {
            if (!entry.is_regular_file()) continue;
            owners.merge(Inspect(entry.path()));
        } catch (const std::exception& e) {
            auto filename = entry.path().filename().u8string();
            Log("Blueprint search skipped " + std::string(filename.begin(),filename.end()) + ": " + e.what());
        }
    }
    return owners;
}
}
