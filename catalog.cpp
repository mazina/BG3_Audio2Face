#define NOMINMAX
#include "catalog.h"
#include "authoring_lsf.h"
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <regex>
#include <set>
#include <algorithm>
#include <sstream>
namespace FacialBake {
Path ioPath(Path file);
using std::runtime_error;
using std::map;
using std::set;
using std::vector;
namespace {
string lower(string s){
    for(auto& c:s)if(c>='A'&&c<='Z')c+=32;
    return s;
}
string trim(string s){
    auto b=s.find_first_not_of(" \t\r\n");
    return b==string::npos?"":s.substr(b,s.find_last_not_of(" \t\r\n")-b+1);
}
string id(string s){
    if(s.size()==38&&s.front()=='{'&&s.back()=='}')s=s.substr(1,36);
    return lower(s);
}
string compact(string s){std::erase(s,'-');return s;}
string rel(const Path& f,const Path& root){
    auto r=f.lexically_relative(root);
    if(!inside(f,root)||r.empty()||r.is_absolute()||*r.begin()==".."||r.native().find(L':')!=std::wstring::npos)
        throw runtime_error("Invalid project path "+utf(f));
    auto str=utf(r);std::replace(str.begin(),str.end(),'\\','/');return str;
}
Json stamp(const Path& f){return fs::exists(ioPath(f))?Json(sha(f)):Json(nullptr);}
struct Db {
    sqlite3* handle=nullptr;
    using Rows=vector<vector<string>>;
    Db(const Db&)=delete;
    explicit Db(Path file,bool ro=false){
        if(sqlite3_open_v2(utf(file).c_str(),&handle,ro?SQLITE_OPEN_READONLY:SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,nullptr)!=SQLITE_OK){
            sqlite3_close(handle);throw runtime_error("Cannot open "+utf(file));
        }
        sqlite3_busy_timeout(handle,10000);
    }
    ~Db(){sqlite3_close(handle);}
    Rows sql(const string& query,vector<string> args={}){
        sqlite3_stmt* raw=nullptr;
        auto check=[&](int rc){if(rc!=SQLITE_OK)throw runtime_error(sqlite3_errmsg(handle));};
        check(sqlite3_prepare_v2(handle,query.c_str(),-1,&raw,nullptr));
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
        int i=0;
        for(auto& a:args)check(sqlite3_bind_text(raw,++i,a.c_str(),-1,SQLITE_STATIC));
        Rows rows;
        int rc;
        while((rc=sqlite3_step(raw))==SQLITE_ROW){
            auto& row=rows.emplace_back();
            for(int j=0;j<sqlite3_column_count(raw);j++){
                auto v=sqlite3_column_text(raw,j); row.emplace_back(v?(const char*)v:"");
            }
        }
        if(rc!=SQLITE_DONE)check(rc);
        return rows;
    }
    Json settings(){
        Json out={{"facial_bakes",Json::object()},{"facial_verified",Json::object()},{"last_bake",""},{"excluded",Json::array()}};
        for(auto& r:sql("select key,value from settings"))out[r[0]]=Json::parse(r[1]);
        return out;
    }
    void put(const string& k,const Json& v){sql("insert or replace into settings(key,value) values (?,?)",{k,v.dump()});}
};
Path workspace(Session& s,Catalog& p){
    auto base=s.local/"MazzleAudio2Face", registry=base/"Projects";
    fs::create_directories(registry);
    auto name=p.root.wstring();
    CharLowerBuffW(name.data(),DWORD(name.size()));
    auto key=digest(utf(name));
    Db db(registry/"locations.sqlite3");
    db.sql("create table if not exists locations(module text, checkout text, home text unique, primary key(module,checkout))");
    db.sql("begin immediate");
    auto entry=db.sql("select home from locations where module=? and checkout=?",{p.module,key});
    auto preferred=base/"Jobs"/p.module;
    auto folder=p.ns;
    if(folder.ends_with("_"+p.module))folder.resize(folder.size()-37);
    // Override the sibling tools folder when migrating older local workspaces.
#ifndef A2F_LEGACY_TOOLS_FOLDER
#define A2F_LEGACY_TOOLS_FOLDER "Tools"
#endif
    auto tools=p.root.parent_path()/A2F_LEGACY_TOOLS_FOLDER;
    vector<Path> candidates{tools/path(folder)/"DialogueVoiceManager"/p.module,preferred,tools/"Mazzle_Native_Audio2Face"/"jobs"/p.module};
    Path selected,active,registered;
    if(!entry.empty()){
        registered=fs::weakly_canonical(path(entry.front()[0]));
        candidates.insert(candidates.begin(),registered);
    }
    set<Path> checked;
    for(auto h:candidates){
        h=fs::weakly_canonical(h);
        if(!checked.insert(h).second||!fs::is_regular_file(h/"Recordings.sqlite3"))continue;
        Db old(h/"Recordings.sqlite3",true);
        auto info=old.settings();
        if(info.value("module","")!=p.module ||fs::weakly_canonical(path(info.value("root","")))!=p.root)continue;
        if(selected.empty())selected=h;
        if(!info["excluded"].empty()||!info["facial_bakes"].empty()||info["last_bake"]!=""||
           (!old.sql("select 1 from sqlite_master where type='table' and name='takes'").empty()&&!old.sql("select 1 from takes limit 1").empty())){
            if(!active.empty())throw runtime_error("Conflicting authoring histories. Reconcile them before publishing.");
            active=h;
        }
    }
    if(!active.empty())selected=active;
    if(!registered.empty() && registered!=selected)throw runtime_error("Registered authoring history missing or belongs to another project.");
    if(selected.empty()){
        selected=preferred;
        if(fs::exists(selected/"Recordings.sqlite3")||!db.sql("select 1 from locations where home=?",{utf(selected)}).empty())
            selected=preferred.parent_path()/(p.module+"-"+key.substr(0,16));
        if(fs::exists(selected/"Recordings.sqlite3"))throw runtime_error("Conflicting checkout history");
    }
    if(!selected.is_absolute()||selected==p.root||inside(selected,p.root))throw runtime_error("Invalid workspace");
    fs::create_directories(selected);
    Db initial(selected/"Recordings.sqlite3");
    initial.sql("begin immediate");
    initial.sql("create table if not exists settings(key text primary key,value text)");
    auto info=initial.settings();
    if(info.value("module",p.module)!=p.module||fs::weakly_canonical(path(info.value("root",utf(p.root))))!=p.root)
        throw runtime_error("Project identity changed");
    initial.put("module",p.module);initial.put("root",utf(p.root));
    initial.sql("commit");
    if(entry.empty())db.sql("insert into locations values (?,?,?)",{p.module,key,utf(selected)});
    db.sql("commit");
    return selected;
}

void install(const Path& target,const Path& source,const Json& expected,const Json& prior){
    if(stamp(target)!=prior)throw runtime_error("File changed during review: "+utf(target));
    if(expected.is_null()){
        if(!fs::remove(target))throw runtime_error("Could not remove "+utf(target));
        return;
    }
    auto bytes=read(source);
    if(expected!=digest(bytes))throw runtime_error("Backup or staged file changed: "+utf(source));
    write(target,bytes);
}
size_t transact(Catalog& p,Session& s,Json plan,const Path& folder,bool undo){
    Db db(p.home/"Recordings.sqlite3");
    db.sql("begin immediate");
    auto settings=db.settings();
    if(settings!=p.settings||plan.at("uid")!=p.module||path(plan.at("root").get<string>())!=p.root||
       settings["facial_bakes"]!=plan.at(undo?"facial":"prior_facial"))
        throw runtime_error("Project history changed. Scan again.");
    for(auto& [f,h]:p.inputs){
        s.check();
        if(!inside(f,p.root)||stamp(f)!=h)throw runtime_error("Project input changed: "+utf(f));
    }
    struct Edit {Path target,backup,file; Json prior,after;};
    vector<Edit> edits;
    for(auto& [key,v]:plan.at("files").items()){
        auto target=p.root/path(key),backup=folder/"Previous"/path(key),file=path(v.at("file").get<string>());
        auto prior=v.at("prior"),after=v.at("sha");
        if(rel(target,p.root)!=key || !inside(backup,folder)||!inside(file,folder)||
           stamp(target)!=(undo?after:prior)||stamp(file)!=after)
            throw runtime_error("Changed file or invalid history: "+key);
        if(!undo&&!prior.is_null())write(backup,read(target));
        if(stamp(backup)!=prior)throw runtime_error("Backup verification failed: "+key);
        edits.push_back({target,backup,file,prior,after});
    }
    if(!undo)write(folder/"Installed.json",plan.dump(2));
    s.check();
    size_t changed=0;
    try{
        for(auto& e:edits){
            if(!inside(e.target,p.root))throw runtime_error("Output path changed");
            if(undo)install(e.target,e.backup,e.prior,e.after);
            else install(e.target,e.file,e.after,e.prior);
            ++changed;
            if(stamp(e.target)!=(undo?e.prior:e.after))throw runtime_error("Installed file verification failed");
        }
        db.put("facial_bakes",plan.at(undo?"prior_facial":"facial"));
        db.put("facial_verified",plan.at(undo?"previous_verified":"verified"));
        db.put("last_bake",undo?plan.at("previous_bake"):Json(utf(folder)));
        db.sql("commit");
    } catch(...){
        bool failed=false;
        while(changed){
            auto& e=edits[--changed];
            try{
                if(undo)install(e.target,e.file,e.after,e.prior);
                else install(e.target,e.backup,e.prior,e.after);
            }catch(...){failed=true;}
        }
        if(failed)throw runtime_error("Rollback incomplete. Check backups at "+utf(folder));
        throw;
    }
    return changed;
}
}
Json Catalog::watch(const Path& file){
    rel(file,root);
    auto h=stamp(file);
    if(inputs.emplace(file,h).first->second!=h)throw runtime_error("Input changed: "+utf(file));
    return h;
}
void Catalog::stage(const Path& file,const string& bytes){
    if(watch(file)!=digest(bytes))staged[file]=bytes;
}
size_t Catalog::publish(Session& s,const Json& facial,const Json& verified){
    auto folder=home/"Builds"/guid();
    if(!inside(folder,home)||fs::exists(folder))throw runtime_error("Invalid build folder");
    Json files=Json::object();
    for(auto& [f,bytes]:staged){
        auto k=rel(f,root);
        auto out=folder/"Staged"/path(k);
        write(out,bytes);
        files[k]={{"file",utf(out)},{"sha",digest(bytes)},{"prior",inputs.at(f)}};
    }
    return transact(*this,s,{{"root",utf(root)},{"uid",module},{"folder",utf(folder)},{"files",files},
        {"facial",facial},{"verified",verified},{"previous_verified",settings.at("facial_verified")},
        {"prior_facial",settings.at("facial_bakes")},{"previous_bake",settings.at("last_bake")}},folder,false);
}
size_t Catalog::undo(Session& s){
    auto folder=path(settings.at("last_bake").get<string>());
    if(!inside(folder,home/"Builds") || !inside(folder,home))throw runtime_error("Invalid bake history");
    return transact(*this,s,Json::parse(read(folder/"Installed.json")),folder,true);
}

#include "catalog_scan.inl"
