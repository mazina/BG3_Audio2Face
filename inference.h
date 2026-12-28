#pragma once
#include "calibration.h"
#include <memory>
#include <onnxruntime_cxx_api.h>
struct DirectMLDiagnostics;
using DirectMLMonitor = std::shared_ptr<DirectMLDiagnostics>;
[[noreturn]] void RaiseDirectMLFailure(DirectMLDiagnostics const& gpu, bool startup, char const* original);
void ConfigureInferenceAssets(std::filesystem::path const& directory,
    void (*log)(std::string const&) = nullptr);
Json InferenceStatus();
Ort::Session CreateDirectMLSession(std::filesystem::path const& model, DirectMLMonitor* monitor = nullptr);
