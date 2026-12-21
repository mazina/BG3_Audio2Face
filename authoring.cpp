#define NOMINMAX
#include "facial_bake.h"
#include "authoring.h"
#include "vendor/pugixml/pugixml.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <fstream>
#include <mutex>
#include <thread>
#include <regex>
#include <algorithm>

namespace FacialBake {
using std::runtime_error;
Path ioPath(Path file) {
    file.make_preferred();
    if(!file.is_absolute()||file.native().starts_with(L"\\\\?\\")) return file;
    auto s=file.lexically_normal().native();
    return s.starts_with(L"\\\\")?Path(L"\\\\?\\UNC\\"+s.substr(2)):Path(L"\\\\?\\"+s);
}
string read(const Path& input) {
    auto file=ioPath(input);
    std::ifstream in(file,std::ios::binary|std::ios::ate);
    auto length=in.tellg();
    if(length<0 || length>1024LL*1024*1024) throw runtime_error("Missing, unreadable or oversized file: "+utf(file));
    string out(size_t(length),'\0');
    if(!in.seekg(0).read(out.data(),out.size())) throw runtime_error("Read failed: "+utf(file));
    return out;
}
void write(const Path& output,const string& bytes) {
    auto file=ioPath(output);
    fs::create_directories(file.parent_path());
    auto temp=file;
    temp+=L"."+path(guid()).wstring()+L".tmp";
    try {
        std::ofstream out(temp,std::ios::binary);
        out.exceptions(std::ios::badbit|std::ios::failbit);
        out.write(bytes.data(),bytes.size());
        out.close();
        for(int i=0;!MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);i++){
            if(i==9 || GetLastError()!=ERROR_ACCESS_DENIED && GetLastError()!=ERROR_SHARING_VIOLATION)
                throw runtime_error("Cannot save "+utf(file));
            Sleep(30);
        }
    } catch(...) { std::error_code ec;fs::remove(temp,ec);throw; }
}
string guid(){
    GUID id{}; wchar_t buf[39]{};
    if(FAILED(CoCreateGuid(&id))||!StringFromGUID2(id,buf,39)) throw runtime_error("GUID generation failed");
    CharLowerBuffW(buf,38);
    return utf(std::wstring(buf+1,buf+37));
}
string digest(const string& bytes){
    unsigned char hash[32];
    if(bytes.size()>ULONG_MAX || BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)bytes.data(),ULONG(bytes.size()),hash,32)<0)
        throw runtime_error("SHA256 failed");
    string result;
    for(auto b:hash) for(auto n:{b>>4,b&15}) result+="0123456789abcdef"[n];
    return result;
}
string sha(const Path& file){return digest(read(file));}
bool inside(const Path& file,const Path& base){
    auto r=fs::weakly_canonical(ioPath(file)).lexically_relative(fs::weakly_canonical(ioPath(base)));
    return !r.empty() && *r.begin()!=".." && r!=".";
}
void Session::check(){
    if(cancel.load()) throw Cancelled{};
    string now;
    try {now=read(root/"lease.txt");} catch(const runtime_error&){}
    if(!now.empty() && now!=lease){ lease=now;seen=GetTickCount64(); }
    if(GetTickCount64()-seen>30000) throw Cancelled{};
}
Json Session::receive(const string& action){
    Path f=root/path(action+".json");
    for(;;Sleep(80)){
        check();
        if(!fs::is_regular_file(f)) continue;
        string bytes;
        try {bytes=read(f);} catch(const runtime_error&){continue;}
        auto msg=Json::parse(bytes,nullptr,false);
        if(msg.is_discarded()) continue;
        if(msg.value("job","")!=job) throw runtime_error("Stale authoring command");
        return msg;
    }
}
void Session::confirm(const string& action){
    if(!receive(action).value("confirmed",false)) throw Cancelled{};
    check();
}
void Session::report(const string& state,const string& message,Json data){
    data["job"]=job; data["seq"]=++seq; data["state"]=state; data["message"]=message;
    write(root/"status.json",data.dump(-1,' ',false,Json::error_handler_t::replace));
    write(root/"revision.txt",std::to_string(seq));
}
static Project linked(const Path& game,const Json& req){
    auto ns=req.at("folder").get<string>(), module=req.at("module").get<string>();
    static const std::regex valid("[A-Za-z0-9_][A-Za-z0-9_. -]{0,159}");
    if(!std::regex_match(ns,valid)||ns.find("..")!=string::npos) throw runtime_error("Invalid module folder");
    auto data=game/"Data", mod=fs::canonical(data/"Mods"/path(ns)), root=mod.parent_path().parent_path();
    auto pub=root/"Public"/path(ns);
    if(mod.filename()!=path(ns)||_wcsicmp(mod.parent_path().filename().c_str(),L"Mods")||
       inside(root,game)||root==game||fs::canonical(data/"Public"/path(ns))!=pub)
        throw runtime_error("Choose a project with Mods and Public linked to the same source outside the game.");
    pugi::xml_document doc;
    auto xml=read(mod/"meta.lsx");
    if(!doc.load_buffer(xml.data(),xml.size())) throw runtime_error("Cannot read meta.lsx");
    auto info=doc.select_node("//node[@id='ModuleInfo']").node();
    auto attr=[&](const char* key){return string(info.find_child_by_attribute("attribute","id",key).attribute("value").value());};
    static const std::regex uuid("[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}");
    if(!std::regex_match(module,uuid)||_stricmp(attr("UUID").c_str(),module.c_str()) || attr("Folder")!=ns)
        throw runtime_error("Loaded module and source identity differ");
    std::transform(module.begin(),module.end(),module.begin(),::tolower);
    return {mod,root,pub,ns,module};
}
static void reap(const Session& s){
    static const std::regex token("[0-9a-f]{32}");
    static const std::regex owned(R"(lease\.txt|ack\.txt|revision\.txt|failure\.txt|status\.(json|tmp)|(scan|select|begin|publish|commit|pose|model[0-9]+)\.json|(Body|Face)(Rig)?\.bin|head[0-9]+\.(bin|GR2))");
    for(auto& dir:fs::directory_iterator(s.root.parent_path())){
        auto root=dir.path();
        if(root==s.root||!std::regex_match(utf(root.filename()),token)||!dir.is_directory()||
           (GetFileAttributesW(root.c_str())&FILE_ATTRIBUTE_REPARSE_POINT))continue;
        bool safe=true;
        auto recent=dir.last_write_time();
        std::vector<Path> files;
        for(auto& item:fs::directory_iterator(root)){
            if(!item.is_regular_file()||!std::regex_match(utf(item.path().filename()),owned)||
               (GetFileAttributesW(item.path().c_str())&FILE_ATTRIBUTE_REPARSE_POINT)){safe=false;break;}
            recent=std::max(recent,item.last_write_time());
            files.push_back(item.path());
        }
        if(!safe||(!fs::exists(root/"ack.txt")&&fs::file_time_type::clock::now()-recent<std::chrono::hours(24))) continue;
        for(auto& file:files)fs::remove(file);
        fs::remove(root);
    }
}
static void run(Session& s){
    s.report("working","Starting exporter…");
    try {reap(s);}catch(const fs::filesystem_error&){}
    auto req=s.receive("scan");
    auto action=req.value("action","");
    if(action=="pose") return pose(s,req,s.root.parent_path().parent_path().parent_path().parent_path()/"Animations");
    if(action=="projects"){
        auto list=Json::array();
        for(auto& m:req.at("modules")){
            s.check();
            try{linked(s.game,m);list.push_back(m);}catch(const std::exception&){}
        }
        s.report("done",list.empty()?"Link the Mods and Public folders, then refresh.":"Choose a linked project.",{{"projects",list}});
        return;
    }
    dialogue(s,linked(s.game,req));
}
// The pinned plugin owns exactly one worker. Never wait under the loader lock.
struct Owner {
    std::mutex lock;
    string current;
    std::atomic_bool cancel{false};
    std::atomic_int result{0};
};
static Owner& owner(){static Owner* state=new Owner;return *state;}
static int execute(Session& s) noexcept {
    try {
        try {run(s);return 0;}
        catch(const Cancelled&){s.report("cancelled","Cancelled. Completed clips are saved for the next matching batch.");return 2;}
        catch(const std::exception& ex){
            s.report("failed",string(ex.what()).substr(0,750));
            write(s.root/"failure.txt",ex.what());
        }
    } catch(...) {}
    return 1;
}
void Launcher::start(Path const& assets,std::string_view id){
    ValidateId(id);
    auto& o=owner();
    std::lock_guard lock(o.lock);
    if(o.result==-1) throw runtime_error("An export is already running");
    auto value=_wgetenv(L"LOCALAPPDATA");
    if(!value||!*value) throw runtime_error("Missing local app data folder");
    auto local=Path(value);
    auto mail=local/L"Larian Studios/Baldur's Gate 3/Script Extender/Mazzle_Lib/ScriptExtender/audio2face/bake";
    auto root=mail/path(string(id));
    fs::create_directories(root);
    if(!inside(root,mail)||fs::canonical(root).parent_path()!=fs::canonical(mail)||
        (GetFileAttributesW(root.c_str())&FILE_ATTRIBUTE_REPARSE_POINT)) throw runtime_error("Invalid export directory");
    auto game=fs::canonical(assets.parent_path().parent_path().parent_path());
    HMODULE module{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&execute),&module)) throw runtime_error("Cannot retain exporter DLL");
    o.current=id;o.cancel=false;o.result=-1;
    try {
        std::thread([&o,s=Session{string(id),root,game,local,o.cancel,{},GetTickCount64()}]() mutable noexcept {
            int result=execute(s);
            try {
                static const std::regex part(R"((Body|Face)(Rig)?\.bin|pose\.json|head[0-9]+\.(bin|GR2))");
                for(auto& f:fs::directory_iterator(s.root))
                    if(f.is_regular_file() && std::regex_match(utf(f.path().filename()),part)) fs::remove(f);
            }catch(...){}
            o.result=result;
        }).detach();
    } catch(...){o.result=1; throw;}
}
string Launcher::status(std::string_view id){
    ValidateId(id);
    auto& o=owner();
    std::lock_guard lock(o.lock);
    if(o.current!=id) return "missing";
    switch(o.result.load()){case -1:return "running";case 0:return "finished";case 2:return "cancelled";default:return "failed:1";}
}
void Launcher::stop(std::string_view id){
    auto& o=owner();
    std::lock_guard lock(o.lock);
    if(id.empty()||id==o.current)o.cancel=true;
}
}
