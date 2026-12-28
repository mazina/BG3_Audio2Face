#pragma once
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <vector>
#include <string>
#include <memory>
#include <algorithm>
#include <cwchar>

namespace GameGpu {
using Microsoft::WRL::ComPtr;

struct Candidate {
    UINT index;
    DXGI_ADAPTER_DESC1 info;
    ComPtr<IDXGIAdapter3> adapter;
    UINT64 local = 0;
    UINT64 render = 0;
};

inline void Attribute(std::vector<Candidate>& list, DWORD pid, const wchar_t* name, UINT64 time) {
    DWORD process, hi, lo;
    UINT physical, engine;
    wchar_t type[16]{};
    if (!name || !time || swscanf_s(name, L"pid_%lu_luid_0x%lx_0x%lx_phys_%u_eng_%u_engtype_%15ls",
            &process, &hi, &lo, &physical, &engine, type, unsigned(std::size(type))) != 6 ||
            process != pid || _wcsicmp(type, L"3D") != 0) return;
    for (auto& c : list) {
        LUID id = c.info.AdapterLuid;
        if (DWORD(id.HighPart) == hi && id.LowPart == lo) c.render += time;
    }
}

// The raw cumulative 3D time needs a single sample. Ignore copy, display and compute engines.
inline void Read3D(std::vector<Candidate>& list, DWORD pid) {
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> lib(
        LoadLibraryExW(L"pdh.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary);
    if (!lib) return;
    auto proc = [&](const char* name) { return GetProcAddress(lib.get(), name); };
    auto open = reinterpret_cast<decltype(&PdhOpenQueryW)>(proc("PdhOpenQueryW"));
    auto close = reinterpret_cast<decltype(&PdhCloseQuery)>(proc("PdhCloseQuery"));
    auto add = reinterpret_cast<decltype(&PdhAddEnglishCounterW)>(proc("PdhAddEnglishCounterW"));
    auto sample = reinterpret_cast<decltype(&PdhCollectQueryData)>(proc("PdhCollectQueryData"));
    auto get = reinterpret_cast<decltype(&PdhGetRawCounterArrayW)>(proc("PdhGetRawCounterArrayW"));
    if (!open || !close || !add || !sample || !get) return;
    PDH_HQUERY q{};
    if (open(nullptr, 0, &q) != ERROR_SUCCESS) return;
    std::unique_ptr<void, decltype(close)> guard(q, close);
    PDH_HCOUNTER counter{};
    if (add(q, L"\\GPU Engine(*)\\Running Time", 0, &counter) != ERROR_SUCCESS ||
        sample(q) != ERROR_SUCCESS) return;
    DWORD bytes=0, count=0;
    if (get(counter,&bytes,&count,nullptr) != PDH_MORE_DATA || !bytes || bytes > 16*1024*1024) return;
    std::vector<BYTE> data(bytes);
    auto items = reinterpret_cast<PDH_RAW_COUNTER_ITEM_W*>(data.data());
    if (get(counter,&bytes,&count,items) != ERROR_SUCCESS) return;
    for (DWORD i=0; i<count; ++i) {
        const auto& v = items[i].RawValue;
        if ((v.CStatus == PDH_CSTATUS_VALID_DATA || v.CStatus == PDH_CSTATUS_NEW_DATA) && v.FirstValue > 0)
            Attribute(list,pid,items[i].szName,UINT64(v.FirstValue));
    }
}

struct Choice {
    UINT index = 0;
    std::string name;
    const char* source = "default";
};

inline Choice Pick(const Candidate& gpu, const char* source) {
    char name[512]{};
    WideCharToMultiByte(CP_UTF8,0,gpu.info.Description,-1,name,sizeof(name),nullptr,nullptr);
    return {gpu.index,name,source};
}

inline Choice Decide(const std::vector<Candidate>& list, LUID preferred) {
    if (list.empty()) return {};
    if (list.size()==1) return Pick(list.front(),"single_gpu");
    const Candidate* busiest = nullptr;
    const Candidate* largest = nullptr;
    const Candidate* fallback = &list.front();
    for (const auto& c : list) {
        if (c.render && (!busiest || c.render > busiest->render ||
            (c.render == busiest->render && c.local > busiest->local))) busiest = &c;
        if (c.local >= 64ull*1024*1024 && (!largest || c.local > largest->local)) largest = &c;
        const auto id = c.info.AdapterLuid;
        if (id.LowPart == preferred.LowPart && id.HighPart == preferred.HighPart) fallback = &c;
    }
    if (busiest) return Pick(*busiest,"bg3_3d_time");
    if (largest) return Pick(*largest,"process_memory");
    return Pick(*fallback,preferred.LowPart || preferred.HighPart ? "high_performance" : "first_hardware");
}

inline Choice Select() {
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)))) return {};
    std::vector<Candidate> list;
    for (UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> base;
        if (FAILED(factory->EnumAdapters1(i,&base))) break;
        Candidate gpu{i};
        if (FAILED(base->GetDesc1(&gpu.info)) || (gpu.info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        base.As(&gpu.adapter);
        list.push_back(std::move(gpu));
    }
    if (list.size() <= 1) return Decide(list,{});

    // SE 33 starts the inference worker before SDL_Init returns. Wait only on this
    // worker for the renderer's first allocations, before opening a DirectML device.
    const auto start = GetTickCount64();
    for (;;) {
        bool active=false;
        for (auto& gpu : list) {
            DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
            if (gpu.adapter && SUCCEEDED(gpu.adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&mem))) {
                gpu.local = mem.CurrentUsage;
                if (gpu.local >= 64ull*1024*1024) active=true;
            }
        }
        if (active || GetTickCount64()-start >= 5000) break;
        Sleep(100);
    }
    Read3D(list,GetCurrentProcessId());

    // Test capabilities only after sampling, so probing adapters can't influence selection.
    std::erase_if(list,[&](const Candidate& gpu) {
        ComPtr<IDXGIAdapter1> base;
        return FAILED(factory->EnumAdapters1(gpu.index,&base)) ||
            FAILED(D3D12CreateDevice(base.Get(),D3D_FEATURE_LEVEL_11_0,__uuidof(ID3D12Device),nullptr));
    });
    LUID preferred{};
    ComPtr<IDXGIFactory6> ranked;
    if (SUCCEEDED(factory.As(&ranked))) {
        for (UINT i=0;;++i) {
            ComPtr<IDXGIAdapter1> base;
            if (FAILED(ranked->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                       IID_PPV_ARGS(&base)))) break;
            DXGI_ADAPTER_DESC1 info{};
            if (FAILED(base->GetDesc1(&info))) continue;
            if (std::any_of(list.begin(),list.end(),[&](const Candidate& c) {
                    return info.AdapterLuid.HighPart == c.info.AdapterLuid.HighPart &&
                           info.AdapterLuid.LowPart == c.info.AdapterLuid.LowPart;
                })) {
                preferred=info.AdapterLuid;
                break;
            }
        }
    }
    return Decide(list,preferred);
}
}
