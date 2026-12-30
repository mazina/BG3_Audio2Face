#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>

// One fixed-size record per worker. All strings must be literals. No pointers
// to exceptions, requests, COM objects or model memory survive the failure.
namespace NativeDiagnostics {
struct Failure {
    const char* stage;
    const char* code;
    const char* asset = nullptr;
    uint64_t used = 0, budget = 0, beforeUsed = 0, beforeBudget = 0;
    uint64_t request = 0, commitFree = 0;
    bool commitKnown = false, hasReason = false, restart = false;
    HRESULT reason = S_OK;
    int vkResult = 0;
    ULONGLONG time = 0;

    void readCommit() noexcept {
        MEMORYSTATUSEX m{sizeof m};
        if (GlobalMemoryStatusEx(&m)) {
            commitKnown = true;
            commitFree = m.ullAvailPageFile;
        }
    }
};

struct Slot {
    SRWLOCK lock = SRWLOCK_INIT;
    Failure last{};

    void record(Failure f) noexcept {
        f.time = GetTickCount64();
        AcquireSRWLockExclusive(&lock);
        last = f;
        ReleaseSRWLockExclusive(&lock);
    }

    template<class Json> void append(Json& out, const char* key = "last_failure") {
        AcquireSRWLockShared(&lock);
        const Failure f = last;
        ReleaseSRWLockShared(&lock);
        if (!f.code) return;
        auto& j = out[key];
        j = {{"stage",f.stage},{"code",f.code},{"age_ms",GetTickCount64()-f.time},
             {"restart_required",f.restart}};
        if (f.asset) j["asset"] = f.asset;
        if (f.request) j["request_bytes"] = f.request;
        if (f.commitKnown) j["commit_free_bytes"] = f.commitFree;
        if (f.vkResult) j["vk_result"] = f.vkResult;
        if (f.hasReason) {
            char hex[16];
            std::snprintf(hex,sizeof hex,"0x%08X",unsigned(f.reason));
            j["device_reason"] = hex;
        }
        if (f.budget) {
            j["used_bytes"] = f.used;
            j["budget_bytes"] = f.budget;
            j["pressure"] = f.used >= f.budget - f.budget/20;
        }
        if (f.beforeBudget) {
            j["before_used_bytes"] = f.beforeUsed;
            j["before_budget_bytes"] = f.beforeBudget;
            j["before_pressure"] = f.beforeUsed >= f.beforeBudget - f.beforeBudget/20;
        }
    }
};
inline Slot worker, calibration;

template<class Json> void adapter(Json& out, int index, const char* name, const char* source, uint64_t id) {
    if (index < 0) return;
    out["gpu_index"] = index;
    out["gpu_name"] = name;
    out["gpu_selection"] = source;
    if (id) {
        char hex[17];
        std::snprintf(hex,sizeof hex,"%016llX",static_cast<unsigned long long>(id));
        out["gpu_luid"] = hex;
    }
}
}
