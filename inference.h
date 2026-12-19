#pragma once
#include "calibration.h"
#include <onnxruntime_cxx_api.h>
void ConfigureInferenceAssets(std::filesystem::path const& directory);
Json InferenceStatus();
Ort::Session CreateDirectMLSession(std::filesystem::path const& model);
