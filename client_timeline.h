#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>

// Client cinematic timeline adapter for the DX11 and Vulkan executables.
namespace ClientTimeline {
using Bytes = std::byte;
struct Guid { uint64_t lo, hi; bool operator==(const Guid&) const = default; };
template <class T> inline T Read(const void* object, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const Bytes*>(object) + offset, sizeof(value));
    return value;
}

struct Phase {
    Bytes* system;
    const Bytes* record;
    Guid id;
    bool held;
    std::string visit;
};

struct Engine {
    Bytes* base{};
    uint32_t client{}, systemIndex{}, getData{}, find{}, complete{};
    std::string error;
};

struct Section {
    uint32_t begin{}, size{};
    bool Contains(int64_t address, size_t bytes) const {
        return address >= begin && bytes <= size && uint64_t(address - begin) <= size - bytes;
    }
};

inline Engine Discover(Bytes* base) {
    Engine engine{};
    engine.base = base;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x100000) {
        engine.error = "invalid executable header";
        return engine;
    }
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        engine.error = "expected an x64 executable";
        return engine;
    }
    Section code{}, data{};
    auto sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        Section region{s.VirtualAddress, s.Misc.VirtualSize};
        if (uint64_t(region.begin) + region.size > nt->OptionalHeader.SizeOfImage) continue;
        if (std::memcmp(s.Name, ".text\0\0\0", 8) == 0 && (s.Characteristics & IMAGE_SCN_MEM_EXECUTE)) code = region;
        if (std::memcmp(s.Name, ".data\0\0\0", 8) == 0 && (s.Characteristics & IMAGE_SCN_MEM_WRITE)) data = region;
    }
    if (!code.size || !data.size) {
        engine.error = "missing code or data section";
        return engine;
    }

    // Match instructions including member displacements and strides. Wildcards cover
    // relative operands whose values depend on where the linker placed the code.
    auto locate = [&](const char* name, const short* pattern, size_t length,
                      size_t operand, const Section& destination, size_t width, uint32_t& result) {
        auto cursor = reinterpret_cast<const unsigned char*>(base + code.begin);
        auto end = cursor + code.size;
        while (size_t(end - cursor) >= length) {
            auto hit = static_cast<const unsigned char*>(std::memchr(cursor, pattern[0], end - cursor - length + 1));
            if (!hit) break;
            cursor = hit + 1;
            size_t j = 1;
            while (j < length && (pattern[j] < 0 || pattern[j] == hit[j])) ++j;
            if (j != length) continue;
            if (result) {
                engine.error = std::string(name) + ": ambiguous landmark";
                return false;
            }
            int64_t next = reinterpret_cast<const Bytes*>(hit) - base + operand + 4;
            int64_t target = next + Read<int32_t>(hit, operand);
            if (!destination.Contains(target, width)) {
                engine.error = std::string(name) + ": target outside expected section";
                return false;
            }
            result = static_cast<uint32_t>(target);
        }
        if (!result) engine.error = std::string(name) + ": landmark missing";
        return result != 0;
    };
    static constexpr short client[] = {
        0x4c, 0x8b, 0x3d, -1, -1, -1, -1, 0x4d, 0x8b, 0x87, 0x98, 0x00,
        0x00, 0x00, 0x49, 0x63, 0x88, 0x48, 0x03, 0x00, 0x00, 0x85, 0xc9, 0x74,
        -1, 0x4c, 0x63, 0x15, -1, -1, -1, -1, 0x49, 0x8b, 0xc2, 0x33,
        0xd2
    };
    static constexpr short systemIndex[] = {
        0x8b, 0x05, -1, -1, -1, -1, 0x48, 0x69, 0xc8, 0xf8, 0x00, 0x00,
        0x00, 0x8b, 0x05, -1, -1, -1, -1, 0x48, 0x69, 0xd0, 0xf8, 0x00,
        0x00, 0x00, 0x49, 0x03, 0xd0, 0x4e, 0x8b, 0x04, 0x01, 0x48, 0x8b, 0x12,
        0x48, 0x8b, 0xcf, 0xe8, -1, -1, -1, -1, 0x48, 0x8b, 0xcf, 0xe8,
        -1, -1, -1, -1, 0x48, 0x8b, 0xcf
    };
    static constexpr short getData[] = {
        0xe8, -1, -1, -1, -1, 0x48, 0x85, 0xc0, 0x74, -1, 0x4c, 0x8d,
        0x40, 0x08, 0x48, 0x8d, 0x53, 0x10, 0x49, 0x8b, 0xcf, 0xe8, -1, -1,
        -1, -1, 0x48, 0x8b, 0x45, 0xe7
    };
    static constexpr short find[] = {
        0xe8, -1, -1, -1, -1, 0x48, 0x85, 0xc0, 0x74, -1, 0x40, 0x84,
        0xff, 0x74, -1, 0x4c, 0x8b, 0x4c, 0x24, 0x50, 0x48, 0x8d, 0x90, 0xa8,
        0x00, 0x00, 0x00, 0xf3, 0x0f, 0x10, 0x54, 0x24, 0x48
    };
    static constexpr short complete[] = {
        0xe8, -1, -1, -1, -1, 0x8b, 0x4c, 0x24, 0x58, 0x41, 0xff, 0xc4,
        0x4c, 0x8b, 0x54, 0x24, 0x50, 0x49, 0x83, 0xc7, 0x50, 0x49, 0x83, 0xed,
        0x01, 0x75, -1, 0x4c, 0x8b, 0x44, 0x24, 0x70
    };
    if (!locate("client", client, std::size(client), 3, data, sizeof(void*), engine.client) ||
        !locate("system index", systemIndex, std::size(systemIndex), 2, data, sizeof(int), engine.systemIndex) ||
        !locate("timeline data", getData, std::size(getData), 1, code, 1, engine.getData) ||
        !locate("dialogue lookup", find, std::size(find), 1, code, 17, engine.find) ||
        !locate("phase completion", complete, std::size(complete), 1, code, 1, engine.complete))
        return engine;

    // These non-leaf native calls both require a real x64 unwind function entry.
    const auto& unwind = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (unwind.Size < sizeof(RUNTIME_FUNCTION) || unwind.Size % sizeof(RUNTIME_FUNCTION) ||
        uint64_t(unwind.VirtualAddress) + unwind.Size > nt->OptionalHeader.SizeOfImage) {
        engine.error = "invalid x64 unwind directory";
        return engine;
    }
    auto first = reinterpret_cast<const RUNTIME_FUNCTION*>(base + unwind.VirtualAddress);
    auto last = first + unwind.Size / sizeof(RUNTIME_FUNCTION);
    auto functionEntry = [&](uint32_t target) {
        auto entry = std::lower_bound(first, last, target,
            [](const RUNTIME_FUNCTION& f, uint32_t rva) { return f.BeginAddress < rva; });
        return entry != last && entry->BeginAddress == target && entry->EndAddress > target &&
            code.Contains(target, entry->EndAddress - target);
    };
    if (!functionEntry(engine.getData) || !functionEntry(engine.complete)) {
        engine.error = "timeline data or phase completion: invalid native function entry";
        return engine;
    }

    // Check the leaf function itself: dictionary size at +0xba8, system and
    // dialogue ID arguments, empty-map branch. A redirected call must fail closed.
    static constexpr unsigned char lookupEntry[] = {0x48,0x63,0x81,0xa8,0x0b,0,0,0x4c,0x8b,0xd1,0x44,0x8b,0xc2,0x85,0xc0,0x74};
    if (std::memcmp(base + engine.find, lookupEntry, sizeof(lookupEntry)) != 0)
        engine.error = "dialogue lookup: unexpected map layout or calling convention";
    return engine;
}

inline const Engine& Resolve() {
    static const Engine engine = [] {
        auto module = GetModuleHandleW(nullptr);
        if (module == GetModuleHandleW(L"bg3_dx11.exe") || module == GetModuleHandleW(L"bg3.exe"))
            return Discover(reinterpret_cast<Bytes*>(module));
        Engine other{};
        other.error = "unrecognized game executable";
        return other;
    }();
    return engine;
}

inline const Bytes* ActiveRecord(const Engine& engine, Bytes* system, Bytes* timeline, Guid id, Guid node) {
    // TimelineData maps this live timeline's GUID to its local ECS handle.
    auto map = system + 0xb60;
    auto keys = Read<const Guid*>(map, 0x20);
    auto values = Read<const uint64_t*>(map, 0x30);
    auto count = Read<uint32_t>(map, 0x2c);
    if (!keys || !values) return nullptr;
    auto world = Read<Bytes*>(system, 8);
    if (!world) return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        if (keys[i] != id) continue;
        using GetData = const Bytes* (*)(Bytes*, uint64_t);
        auto data = reinterpret_cast<GetData>(engine.base + engine.getData)(world,values[i]);
        if (!data || Read<Guid>(data,8)!=id ||
            Read<int>(data,0x60)!=Read<int>(timeline,0x528)) return nullptr;
        auto nodes = Read<const Bytes*>(data,0x68);
        auto length = Read<uint32_t>(data,0x74);
        if (!nodes || !length) return nullptr;
        auto active = nodes + (length-1)*size_t(0x50);
        if (Read<Guid>(active,0)!=node) return nullptr;
        return active;
    }
    return nullptr;
}

inline std::optional<Phase> Current(uint32_t dialog) {
    const auto& engine = Resolve();
    if (!engine.error.empty()) return {};
    // The same EoCClient, system index and lookup the native handlers use.
    auto client = Read<Bytes*>(engine.base, engine.client);
    auto world = client ? Read<Bytes*>(client, 0x1a8) : nullptr;
    if (!world) return {};
    int index = Read<int>(engine.base, engine.systemIndex);
    auto entries = Read<Bytes*>(world, 0x30);
    if (!entries || index < 0 || index >= Read<int>(world, 0x3c)) return {};
    auto system = Read<Bytes*>(entries, static_cast<size_t>(index) * 0xf8);
    if (!system) return {};
    using Find = Bytes* (*)(Bytes*, uint32_t);
    auto timeline = reinterpret_cast<Find>(engine.base + engine.find)(system, dialog);
    if (!timeline || Read<uint32_t>(timeline, 0x528) != dialog) return {};
    if (!Read<Bytes*>(timeline, 0x178) && !Read<Bytes*>(timeline, 0x180)) return {};
    auto header = Read<Bytes*>(timeline, 0x10);
    auto phase = Read<uint64_t>(timeline, 8);
    if (!header || phase >= Read<uint32_t>(header, 0x1c)) return {};
    auto phases = Read<Bytes*>(header, 0x10);
    if (!phases) return {};
    float end = Read<float>(phases, phase * 0x50 + 0xc);
    if (!std::isfinite(end) || end < 0) return {};
    auto id = Read<Guid>(timeline, 0xa8);
    auto node = Read<Guid>(timeline, 0x530);
    auto record = ActiveRecord(engine, system, timeline, id, node);
    auto play = Read<uint32_t>(timeline, 0x40);
    char visit[112];
    std::snprintf(visit, sizeof(visit), "%016llx%016llx/%016llx%016llx/%llu/%u",
        static_cast<unsigned long long>(id.lo), static_cast<unsigned long long>(id.hi),
        static_cast<unsigned long long>(node.lo), static_cast<unsigned long long>(node.hi),
        static_cast<unsigned long long>(phase), play);
    return Phase{system,record,id,Read<uint8_t>(timeline,0x24) != 0,visit};
}

inline const char* RequestEnd(const Phase& phase) {
    // The completed-node consumer copies this active record into its queue.
    using Admit = void (*)(Bytes*, const Bytes*, bool, uint32_t, float, const Guid*);
    const auto& engine = Resolve();
    reinterpret_cast<Admit>(engine.base + engine.complete)(
        phase.system, phase.record, false, 0x80, 0.0f, &phase.id);
    return "queued";
}
} // namespace ClientTimeline
