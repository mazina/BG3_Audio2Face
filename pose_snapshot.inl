#pragma once
#include <array>
#include <cmath>
#include <vector>

// Snapshot the renderer's current mesh-space skinning matrices. Binding order
// belongs to the exact source mesh, not the actor skeleton. No actor mutation.
namespace PoseSnapshot {
using Matrix = std::array<float,12>;
static_assert(sizeof(Matrix)==48);
constexpr size_t MaxMeshes=64, MaxBones=4096, MaxTotal=16384;

// Both retail getters use MeshBinding::Pose1 (+0x10) and count (+0x20).
// Revalidate the layout before accepting a new executable.
constexpr bool SupportedBuild(bool dx11, bool vulkan, DWORD stamp, DWORD size) {
    return (dx11 && stamp==0x6ab1357d && size==0x65b5000)
        || (vulkan && stamp==0x6ab1367e && size==0x683f000);
}

inline bool SupportedGame() {
    auto game=GetModuleHandleW(nullptr);
    if (!game) return false;
    auto base=reinterpret_cast<Byte const*>(game);
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER const*>(base);
    auto nt=reinterpret_cast<IMAGE_NT_HEADERS64 const*>(base+dos->e_lfanew);
    return SupportedBuild(game==GetModuleHandleW(L"bg3_dx11.exe"),
                          game==GetModuleHandleW(L"bg3.exe"),
                          nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
}

inline void const* BindingMap() {
    if (!RVA_StructRegistry || !RVA_FixedStringText || !RVA_GetRawObject) return nullptr;
    // SE's registered property maps, as used by the native camera bridge.
    struct Registry { Byte** items; uint32_t capacity,size; };
    auto const& maps=*reinterpret_cast<Registry const*>(seBase+RVA_StructRegistry);
    if (!maps.items || maps.size>maps.capacity || maps.size>65536) return nullptr;
    auto text=Se<char const*(*)(void const*)>(RVA_FixedStringText);
    for (uint32_t i=0;i<maps.size;++i) {
        auto map=maps.items[i];
        if (!map) continue;
        auto name=text(map+SeAbi::MapName);
        if (name && !strcmp(name,"MeshBinding")) return map;
    }
    return nullptr;
}

inline bool Copy(void const* mesh, std::vector<Matrix>& out, size_t remaining) {
    // BG3SE GameDefinitions/Render.h, MeshBinding::Pose. The retail
    // GetAnimatableTransform getter uses Pose1 and the signed bone count.
    // Read that same pair from a typed binding without virtual dispatch.
    struct BindingPrefix {
        void const* vmt;
        void const* reserved;
        Matrix const* current;
        Matrix const* previous;
        int16_t bones;
    };
    static_assert(offsetof(BindingPrefix,current)==0x10 && offsetof(BindingPrefix,bones)==0x20);
    auto const* bytes=static_cast<Byte const*>(mesh);
    Matrix const* data=nullptr;
    int16_t signedCount=0;
    memcpy(&signedCount,bytes+offsetof(BindingPrefix,bones),sizeof(signedCount));
    memcpy(&data,bytes+offsetof(BindingPrefix,current),sizeof(data));
    if (!data || signedCount<=0) return false;
    size_t count=size_t(signedCount);
    if (count>MaxBones || count>remaining) throw std::runtime_error("Pose palette exceeds snapshot limit");
    out.resize(size_t(count));
    memcpy(out.data(),data,count*sizeof(Matrix));
    for (auto const& m:out) for (float x:m)
        if (!std::isfinite(x)) throw std::runtime_error("Non-finite pose matrix");
    return true;
}

inline int Read(void* L) {
    return Safe(L,[&] {
        int n=Top(L);
        if (n<1 || n>int(MaxMeshes)) throw std::runtime_error("Expected 1 to 64 MeshBinding objects");
        if (!SupportedGame()) throw std::runtime_error("Pose reader requires BG3 4.1.1.7631656 (DX11 or Vulkan)");
        auto map=BindingMap();
        if (!map) throw std::runtime_error("Pose reader unavailable for this Script Extender build");
        // SE validates the type and lifetime. Resolve all arguments before any
        // allocating work because Lua can reject an expired reference.
        void const* meshes[MaxMeshes]{};
        auto get=Se<void*(*)(void*,int,void const*)>(RVA_GetRawObject);
        for (int i=0;i<n;++i) {
            meshes[i]=get(L,i+1,map);
            if (!meshes[i]) throw std::runtime_error("Missing pose mesh");
        }
        std::vector<std::vector<Matrix>> samples(n);
        size_t remaining=MaxTotal;
        for (int i=0;i<n;++i) {
            Copy(meshes[i],samples[i],remaining);
            remaining-=samples[i].size();
        }
        if (remaining==MaxTotal) throw std::runtime_error("No evaluated pose available on these meshes");
        PushText(L,Json(samples).dump());
        return 1;
    });
}
}
