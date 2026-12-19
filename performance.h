#pragma once
#include "inference.h"
#include <functional>
#include <array>
#include <span>
#include <atomic>
#include <mutex>
#include <thread>
#include <deque>
#include <condition_variable>
struct AudioData{std::vector<float> samples;int rate=16000;};
AudioData DecodeAudio(std::span<uint8_t const>,std::filesystem::path const& assets);
std::vector<float> Resample16k(AudioData const&);
using FacialCondition = std::array<float,10>;
struct InferenceEngine {
 struct Impl;std::unique_ptr<Impl> impl;
 explicit InferenceEngine(std::filesystem::path const&);~InferenceEngine();
 Json infer(std::vector<float>,std::function<bool()> const& cancelled={}, std::function<void(Json)> const& publish={}, std::function<bool(std::vector<float>&)> const& refill={}, std::span<const FacialCondition> conditioning={});
};
class InferenceService {
 struct Job{uint64_t id;std::string bytes;Json source;std::shared_ptr<std::atomic_bool>cancelled;};
 std::mutex mutex;std::condition_variable cv;std::deque<Job>queue;std::map<uint64_t,Json>results;std::map<uint64_t,std::deque<std::string>>pendingFrames;std::map<uint64_t,std::shared_ptr<std::atomic_bool>> tokens;uint64_t nextId=0;std::string state="starting",error;double warmupMs=0;std::filesystem::path assets;
 void run();
public:
 explicit InferenceService(std::filesystem::path p):assets(std::move(p)){}
 void start();uint64_t prepare(std::string_view bytes,Json source);Json poll(uint64_t);std::string pollText(uint64_t,bool compact);void cancel(uint64_t);void reset();Json status();
};
