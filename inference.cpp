#define NOMINMAX
#include <windows.h>
#include "inference.h"
#include <dml_provider_factory.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <optional>
#include <cstdio>
#include "gpu_selection.h"

namespace {
struct LocalMemory {
    UINT64 used = 0, budget = 0;
    bool tight() const { return budget && used >= budget - budget / 20; }
    std::string text() const {
        if (!budget) return "unavailable";
        return std::to_string(used >> 20) + "/" + std::to_string(budget >> 20) + " MiB";
    }
};

std::string Reason(HRESULT hr) {
    char hex[16];
    std::snprintf(hex, sizeof hex, "0x%08lX", static_cast<unsigned long>(hr));
    char const* name = "";
    switch (hr) {
        case S_OK: name = " S_OK"; break;
        case E_OUTOFMEMORY: name = " E_OUTOFMEMORY"; break;
        case DXGI_ERROR_DEVICE_REMOVED: name = " DXGI_ERROR_DEVICE_REMOVED"; break;
        case DXGI_ERROR_DEVICE_HUNG: name = " DXGI_ERROR_DEVICE_HUNG"; break;
        case DXGI_ERROR_DEVICE_RESET: name = " DXGI_ERROR_DEVICE_RESET"; break;
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR: name = " DXGI_ERROR_DRIVER_INTERNAL_ERROR"; break;
        case DXGI_ERROR_INVALID_CALL: name = " DXGI_ERROR_INVALID_CALL"; break;
    }
    return std::string(hex) + name;
}

std::string Diagnosis(std::string message, std::optional<HRESULT> reason, LocalMemory current,
                      LocalMemory before, bool startup) {
    for (char& c : message) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    auto has = [&](char const* s) { return message.find(s) != std::string::npos; };
    bool oom = reason == E_OUTOFMEMORY || has("8007000e") || has("-2147024882") ||
        has("e_outofmemory") || has("out of memory") || has("bad allocation") || has("bad_alloc");
    bool removed = reason == DXGI_ERROR_DEVICE_REMOVED || has("887a0005") ||
        has("dxgi_error_device_removed") || has("-2005270523");
    bool specific = (reason && FAILED(*reason) && *reason != DXGI_ERROR_DEVICE_REMOVED &&
                     *reason != E_OUTOFMEMORY) || has("887a0006") || has("887a0007") ||
                     has("device_hung") || has("device_reset") || has("driver_internal_error");
    // A local budget is process-specific and may include shared memory on UMA.
    // Device loss alone (including localized 887A0005 errors) does not establish OOM.
    if (oom) {
        if (current.tight()) return "Out of memory. GPU memory pressure is likely.";
        return "Out of memory. The allocation may involve system or GPU memory.";
    }
    if (specific) return "Graphics device failure. Check the device reason below.";
    if (removed) {
        if (current.tight()) return "Graphics device lost. GPU memory pressure is a likely contributor.";
        if (startup && before.tight()) return "Graphics device lost. GPU memory was tight before startup.";
        return "Graphics device lost. Cause unknown.";
    }
    return "DirectML session failed.";
}
}

struct DirectMLDiagnostics {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    LocalMemory before;
    HRESULT deviceResult = E_FAIL;

    LocalMemory memory() const {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (!adapter || FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
            return {};
        return {info.CurrentUsage, info.Budget};
    }

    bool capture(UINT index) {
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter1> base;
        DXGI_ADAPTER_DESC1 info{};
        if (FAILED(deviceResult = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
            FAILED(deviceResult = factory->EnumAdapters1(index, &base)) ||
            FAILED(deviceResult = base->GetDesc1(&info))) return false;
        if (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            deviceResult = DXGI_ERROR_UNSUPPORTED;
            return false;
        }
        base.As(&adapter);
        before = memory();
        // The bundled ORT default provider opens this DXGI index at FL 11_0. D3D12 returns
        // the same per-adapter device in this process. Keep it BEFORE possible loss.
        deviceResult = D3D12CreateDevice(base.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
        return SUCCEEDED(deviceResult);
    }
};

namespace {
void (*failureLog)(std::string const&) = nullptr;
std::atomic<const GameGpu::Choice*> selectedGpu{nullptr};

std::string GpuLabel(const GameGpu::Choice& gpu) {
    return "DXGI adapter " + std::to_string(gpu.index) + " " + gpu.name + " (" + gpu.source + ")";
}
}

static std::string DescribeFailure(DirectMLDiagnostics const& gpu, bool startup, char const* original) {
    std::optional<HRESULT> reason;
    if (gpu.device) reason = gpu.device->GetDeviceRemovedReason();
    auto now = gpu.memory();
    std::string detail = Diagnosis(original, reason ? reason : std::optional<HRESULT>(gpu.deviceResult),
                                   now, gpu.before, startup);
    detail += startup ? "\nDirectML startup" : "\nDirectML inference";
    detail += " | GetDeviceRemovedReason=";
    detail += reason ? Reason(*reason) : "unavailable (device setup " + Reason(gpu.deviceResult) + ")";
    if (auto gpuInfo = selectedGpu.load()) detail += "\n" + GpuLabel(*gpuInfo);
    detail += "\nGPU local usage/budget (process): " + now.text();
    if (startup) detail += " | before startup: " + gpu.before.text();
    detail += "\n";
    detail += original;
    return detail;
}

void RaiseDirectMLFailure(DirectMLDiagnostics const& gpu, bool startup, char const* original) {
    auto detail = DescribeFailure(gpu, startup, original);
    if (failureLog) failureLog(detail);
    throw std::runtime_error(detail);
}


namespace {
std::filesystem::path directory;
std::once_flag loaded;
std::atomic<char const*> activeQueue{"uninitialized"};

void LoadDirectML() {
    std::call_once(loaded, [] {
        if (directory.empty()) throw std::runtime_error("DirectML asset directory is not configured");
        if (!LoadLibraryExW((directory / L"DirectML.dll").c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) {
            throw std::runtime_error("Bundled DirectML.dll could not be loaded");
        }
    });
}

Ort::Env& Environment() {
    static Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "MazzleAudio2Face");
    return env;
}

Ort::SessionOptions SessionOptions() {
    Ort::SessionOptions options;
    options.DisableMemPattern();
    options.SetExecutionMode(ORT_SEQUENTIAL);
    options.SetIntraOpNumThreads(2);
    return options;
}

bool IsVulkanGame() {
    // Module handles for the main executable and its filename must both match.
    return GetModuleHandleW(L"bg3.exe") == GetModuleHandleW(nullptr);
}

bool TryComputeQueue(OrtDmlApi const& api, Ort::SessionOptions& options, ID3D12Device* device) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDMLDevice> dml;
    // Same adapter, priority, timeout flags and DirectML feature level as the default provider.
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    desc.Flags = D3D12_COMMAND_QUEUE_FLAG_DISABLE_GPU_TIMEOUT;
    if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) ||
        FAILED(DMLCreateDevice1(device, DML_CREATE_DEVICE_FLAG_NONE, DML_FEATURE_LEVEL_5_0,
            IID_PPV_ARGS(&dml)))) {
        return false;
    }
    Ort::Status status(api.SessionOptionsAppendExecutionProvider_DML1(options, dml.Get(), queue.Get()));
    return status.IsOK();
}
}

void ConfigureInferenceAssets(std::filesystem::path const& path, void (*log)(std::string const&)) {
    failureLog = log;
    directory = path;
}

Json InferenceStatus() {
    auto providers = Ort::GetAvailableProviders();
    Json status = {{"runtime", OrtGetApiBase()->GetVersionString()}, {"linkage", "static"},
        {"providers", providers}, {"directml_available",
            std::find(providers.begin(), providers.end(), "DmlExecutionProvider") != providers.end()},
        {"calibration_backend", "native-cpu"}, {"directml_queue", activeQueue.load()}};
    if (auto gpu = selectedGpu.load()) {
        status["gpu_index"] = gpu->index;
        status["gpu_name"] = gpu->name;
        status["gpu_selection"] = gpu->source;
    }
    return status;
}

Ort::Session CreateDirectMLSession(std::filesystem::path const& model, DirectMLMonitor* monitor) {
    LoadDirectML();
    OrtDmlApi const* api = nullptr;
    Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
        "DML", ORT_API_VERSION, reinterpret_cast<void const**>(&api)));
    // Standalone tools retain their original provider index. Publish once on the
    // worker for diagnostics without doing any graphics discovery in DllMain.
    static const auto choice = (IsVulkanGame() || GetModuleHandleW(L"bg3_dx11.exe") == GetModuleHandleW(nullptr))
        ? GameGpu::Select() : GameGpu::Choice{};
    selectedGpu.store(&choice);
    if (failureLog) failureLog(GpuLabel(choice));
    if (IsVulkanGame()) {
        auto gpu = std::make_shared<DirectMLDiagnostics>();
        auto options = SessionOptions();
        if (gpu->capture(choice.index) && TryComputeQueue(*api, options, gpu->device.Get())) {
            try {
                Ort::Session session(Environment(), model.c_str(), options);
                if (monitor) *monitor = gpu;
                activeQueue.store("compute");
                return session;
            } catch (Ort::Exception const& e) {
                if (failureLog) failureLog("Retrying with default queue. " + DescribeFailure(*gpu, true, e.what()));
                // A driver may accept the queue and reject the compiled model.
                // Release the candidate provider before retrying the standard path.
            }
        }
    }
    auto gpu = std::make_shared<DirectMLDiagnostics>();
    gpu->capture(choice.index); // Diagnostics are optional. Let ORT attempt its normal provider regardless.
    try {
        auto options = SessionOptions();
        Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML(options, int(choice.index)));
        Ort::Session session(Environment(), model.c_str(), options);
        if (monitor) *monitor = gpu;
        activeQueue.store("default");
        return session;
    } catch (std::exception const& e) {
        RaiseDirectMLFailure(*gpu, true, e.what());
    }
}
