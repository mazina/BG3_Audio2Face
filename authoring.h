#pragma once
#include <atomic>
#include <filesystem>
#include <string>
#include <json.hpp>

namespace FacialBake {
namespace fs = std::filesystem;
using Path = fs::path;
using Json = nlohmann::json;
using std::string;
inline Path path(const string& s) { return fs::u8path(s); }
inline string utf(const Path& p) { auto u=p.u8string(); return string(u.begin(),u.end()); }
struct Cancelled {};
string read(const Path& file);
void write(const Path& file,const string& bytes);
string digest(const string& bytes);
string sha(const Path& file);
bool inside(const Path& file,const Path& base);
string guid();
struct Session {
    string job;
    Path root,game,local;
    std::atomic_bool& cancel;
    string lease;
    uint64_t seen=0;
    int seq=0;
    void check();
    Json receive(const string& action);
    void report(const string& state,const string& message, Json data=Json::object());
    void confirm(const string& action);
};
struct Project {
    Path mod,root,pub;
    string ns,module;
};
void pose(Session& s,const Json& request,const Path& output);
void dialogue(Session& s,const Project& p);
}
