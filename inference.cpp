#define NOMINMAX
#include <windows.h>
#include "inference.h"
#include <dml_provider_factory.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>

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

bool TryComputeQueue(OrtDmlApi const& api, Ort::SessionOptions& options) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDMLDevice> dml;
    DXGI_ADAPTER_DESC1 info{};
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapters1(0, &adapter)) ||
        FAILED(adapter->GetDesc1(&info)) || (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        return false;
    }
    // Same adapter, priority, timeout flags and DirectML feature level as the default provider.
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    desc.Flags = D3D12_COMMAND_QUEUE_FLAG_DISABLE_GPU_TIMEOUT;
    if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) ||
        FAILED(DMLCreateDevice1(device.Get(), DML_CREATE_DEVICE_FLAG_NONE, DML_FEATURE_LEVEL_5_0,
            IID_PPV_ARGS(&dml)))) {
        return false;
    }
    Ort::Status status(api.SessionOptionsAppendExecutionProvider_DML1(options, dml.Get(), queue.Get()));
    return status.IsOK();
}
}

void ConfigureInferenceAssets(std::filesystem::path const& path) {
    directory = path;
}

Json InferenceStatus() {
    auto providers = Ort::GetAvailableProviders();
    return {{"runtime", OrtGetApiBase()->GetVersionString()}, {"linkage", "static"},
        {"providers", providers}, {"directml_available",
            std::find(providers.begin(), providers.end(), "DmlExecutionProvider") != providers.end()},
        {"calibration_backend", "native-cpu"}, {"directml_queue", activeQueue.load()}};
}

Ort::Session CreateDirectMLSession(std::filesystem::path const& model) {
    LoadDirectML();
    OrtDmlApi const* api = nullptr;
    Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
        "DML", ORT_API_VERSION, reinterpret_cast<void const**>(&api)));
    if (IsVulkanGame()) {
        auto options = SessionOptions();
        if (TryComputeQueue(*api, options)) {
            try {
                Ort::Session session(Environment(), model.c_str(), options);
                activeQueue.store("compute");
                return session;
            } catch (Ort::Exception const&) {
                // A driver may accept the queue and reject the compiled model.
                // Release the candidate provider before retrying the standard path.
            }
        }
    }
    auto options = SessionOptions();
    Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML(options, 0));
    Ort::Session session(Environment(), model.c_str(), options);
    activeQueue.store("default");
    return session;
}
