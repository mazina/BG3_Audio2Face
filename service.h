#pragma once
#include "calibration.h"
#include <mutex>
#include <condition_variable>
#include <deque>
#include <thread>
#include <memory>
struct CalibrationEngine {
 std::unique_ptr<Canonical> canonical;std::filesystem::path cache;std::string fingerprint;double warmupMs=0;
 CalibrationEngine(std::filesystem::path const& asset,std::filesystem::path const& cachePath);
 Json prepare(std::span<uint8_t const> bytes,std::span<uint8_t const> skeleton,bool useCache=true);
};
class CalibrationService {
 std::mutex mutex;std::condition_variable condition;struct Job{uint64_t id;std::vector<uint8_t>bytes,skeleton;};std::deque<Job>queue;std::map<uint64_t,Json>results;uint64_t nextId=0;std::string state="starting",error;double warmupMs=0;std::filesystem::path asset,cache;
 void run();
public:
 CalibrationService(std::filesystem::path a,std::filesystem::path c):asset(std::move(a)),cache(std::move(c)){}
 void start();uint64_t prepare(std::string_view bytes,std::string_view skeleton);Json poll(uint64_t id);void cancel(uint64_t id);void reset();Json status();
};
