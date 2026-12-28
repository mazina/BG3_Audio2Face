#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "catalog.h"
#include "authoring_gr2.h"
#include "authoring_lsf.h"
#include <windows.h>
#include <set>
#include <array>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace FacialBake {
namespace {
using Node=pugi::xml_node;
using Doc=pugi::xml_document;
using std::to_string;
void require(bool condition,const string& message) {
    if (!condition) throw std::runtime_error(message);
}
string compact(string id) {
    std::erase(id,'-');
    require(id.size()==32 && id.find_first_not_of("0123456789abcdefABCDEF")==string::npos,"Invalid generated resource ID.");
    return id;
}
string relativeName(const Catalog& p,const Path& f) {
    auto u=f.lexically_relative(p.root).generic_u8string();
    return string(u.begin(),u.end());
}
Path binary(Path f) { return f.replace_extension(".lsf"); }
Node field(Node n,const char* key) { return n.find_child_by_attribute("attribute","id",key); }
string get(Node n,const char* key,const char* fallback="") {
    return field(n,key).attribute("value").as_string(fallback);
}
string needed(Node n,const char* key) {
    auto v=get(n,key);
    require(!v.empty(),string("Missing ")+key);
    return v;
}
void put(Node n,const char* key,const string& value,const char* type="FixedString") {
    auto a=n.append_child("attribute");
    a.append_attribute("id")=key;
    a.append_attribute("type")=type;
    a.append_attribute("value")=value.c_str();
}
Node add(Node n,const char* kind,const char* key) {
    Node x=n.append_child(kind);
    x.append_attribute("id")=key;
    return x;
}
Node children(Node n) {
    if (auto c=n.child("children")) return c;
    return n.append_child("children");
}
Node child(Node n,const char* key) { return add(children(n),"node",key); }
string xml(Node n,bool flat=false) {
    std::ostringstream o;
    n.print(o,"  ",flat?pugi::format_raw:pugi::format_default);
    return o.str();
}
// The desktop editor stores ElementTree's indented track fragment as its ownership marker.
string ownership(Node n) {
    unsigned depth=0;
    for (auto p=n.parent();p && p.type()==pugi::node_element;p=p.parent()) ++depth;
    std::ostringstream o;
    n.print(o,"  ",pugi::format_default,pugi::encoding_utf8,depth);
    string result=o.str();
    result=result.substr(result.find_first_not_of(" \r\n"));
    while (!result.empty() && isspace((unsigned char)result.back())) result.pop_back();
    for (size_t pos=0;(pos=result.find("/>",pos))!=string::npos;pos+=3)
        if (pos && result[pos-1]!=' ') result.insert(pos," ");
    return result;
}
Node actorNode(Node n) {
    auto actors=n.select_nodes("children/node[@id='Actor']");
    require(actors.size()==1,"Expected a single timeline actor.");
    return actors.first().node();
}
using Slot=std::tuple<string,string,string>;
struct Window {
    Slot slot;
    double start,end;
    bool overlaps(const Window& b) const { return b.slot==slot && start<b.end && end>b.start; }
};
Window window(Node n,const string& scene) {
    double a=std::stod(get(n,"StartTime","0")), b=std::stod(needed(n,"EndTime"));
    require(std::isfinite(a) && std::isfinite(b) && a<b,"Invalid voice duration.");
    return {{scene,needed(actorNode(n),"UUID"),get(n,"PhaseIndex","0")},a,b};
}
struct Timeline {
    Node components;
    std::map<string,Node> ids;
    std::map<string,std::vector<Node>> voices;
    std::map<std::pair<string,string>,std::vector<Node>> slots;
    void index(Node n) {
        auto id=get(n,"ID");
        if (!id.empty()) require(ids.emplace(id,n).second,"Duplicate timeline component "+id);
        auto type=get(n,"Type");
        if (type=="TLVoice") voices[get(n,"DialogNodeId")].push_back(n);
        if (type=="TLAdditiveAnimation" && get(n,"AnimationSlot")=="1")
            slots[{needed(actorNode(n),"UUID"),get(n,"PhaseIndex","0")}].push_back(n);
    }
    explicit Timeline(Doc& doc) {
        auto c=doc.select_nodes("//node[@id='EffectComponents']/children");
        require(c.size()==1,"Expected a single timeline effect component list.");
        components=c.first().node();
        for (auto n:components.children("node")) index(n);
    }
    Window track(const Json& ref,const string& sourceId,Json& uses,bool& bound,bool apply) {
        string scene=ref.at("scene"),node=ref.at("node");
        require(voices[node].size()==1,"Expected one direct voice cue for "+node);
        auto voice=voices.at(node).front();
        require(get(voice,"ReferenceId",node.c_str())==node,"Indirect voice reference in "+scene);
        auto w=window(voice,scene);
        auto& own=uses[needed(voice,"ID")];
        if (own.is_null()) own={{"id",guid()},{"group",guid()}};
        string id=own.at("id");
        Node other;
        if (ids.contains(id)) {
            other=ids.at(id);
            Doc stored;
            require(stored.load_string(own.value("xml","").c_str()) &&
                    xml(stored.document_element(),true)==xml(other,true),"Manually changed bake track in "+scene);
            bound=bound && get(actorNode(other),"UUID")==std::get<1>(w.slot) && get(other,"AnimationSourceId")==sourceId;
            for (auto k:{"StartTime","EndTime","PhaseIndex"}) bound=bound && get(other,k)==get(voice,k);
        } else bound=false;
        for (auto n:slots[{std::get<1>(w.slot),std::get<2>(w.slot)}])
            if (n!=other) require(!window(n,scene).overlaps(w),"Occupied facial slot in "+scene+" at "+to_string(w.start));
        if (!apply) return w;
        if (other) {
            std::erase(slots[{needed(actorNode(other),"UUID"),get(other,"PhaseIndex","0")}],other);
            ids.erase(id);
            components.remove_child(other);
        }
        auto n=components.insert_child_after("node",voice);
        n.append_attribute("id")="EffectComponent";
        put(n,"Type","TLAdditiveAnimation","LSString");
        put(n,"ID",id,"guid");
        for (auto k:{"StartTime","EndTime","PhaseIndex"}) if (auto attr=field(voice,k)) n.append_copy(attr);
        put(n,"AnimationSourceId",sourceId,"guid");
        put(n,"AnimationSlot","1");
        put(n,"AnimationPlayRate","1","double");
        put(n,"FadeIn","0","double");
        put(n,"FadeOut","0","double");
        put(n,"AnimationGroup",own.at("group"),"guid");
        children(n).append_copy(actorNode(voice));
        index(n);
        own["xml"]=ownership(n);
        return w;
    }
};
void makeBank(Doc& doc,const Json& record,const string& name) {
    doc.load_string(R"(<save><version major="4" minor="0" revision="9" build="0" lslib_meta="v1,bswap_guids,lsf_adjacency"/></save>)");
    auto region=[&](const char* key){ return children(add(add(doc.child("save"),"region",key),"node",key)); };
    auto entry=add(region("AnimationSetBank"),"node","Resource");
    put(entry,"ID",record.at("id"));
    put(entry,"Name",name,"LSString");
    auto bank=child(child(entry,"AnimationSet"),"AnimationBank");
    put(bank,"ShortNameSetId","00000000-0000-0000-0000-000000000000","guid");
    auto sub=child(child(bank,"AnimationSubSets"),"Object");
    put(sub,"FallBackSubSet","");
    put(sub,"MapKey","");
    auto anim=child(sub,"Animation"),resources=region("AnimationBank");
    for (auto& rec:record.at("clips")) {
        auto object=child(anim,"Object");
        put(object,"ID",rec.at("id"));
        put(object,"MapKey",rec.at("short"));
        auto r=add(resources,"node","Resource");
        string file=rec.at("path");
        put(r,"ID",rec.at("id"));
        put(r,"Name",utf(path(file).stem()),"LSString");
        put(r,"Duration",rec.at("duration").dump(),"float");
        put(r,"TimeStep","0.016666666666666666","float");
        put(r,"Looping","False","bool");
        put(r,"IsPoseBank","False","bool");
        put(r,"SkeletonResource",record.at("skeleton"));
        put(r,"SourceFile",file,"LSString");
        put(r,"Template",file.substr(0,file.find_last_of('.'))+".Anim.0");
    }
}

#include "dialogue_capture.inl"

struct Resource { Path file; Node node; };
struct Head {
    std::set<Path> inputs;
    Resource asset;
    string id,source,skeleton,error;
};
struct Item {
    Head* head;
    Path model,base,marker,clip;
    Json signature,refs,ready;
    string id;
    double limit=INFINITY;
};
struct Batch {
    Session& s;
    Catalog& p;
    std::map<Path,Doc> docs;
    std::map<Path,Timeline> timelines;
    std::set<Path> verified,edited;
    std::map<std::pair<string,string>,std::vector<Resource>> index;
    std::map<string,Head> heads;
    std::map<string,std::pair<Path,string>> models,skeletons;
    size_t transferId=0;
    Json rows=Json::array(),skips=Json::array();
    Json state;
    std::map<string,Item> pending;
    std::map<Slot,std::vector<Window>> slots;
    std::set<string> checked;
    int current=0,existing=0,resumed=0;
    string scene,mode;
    Batch(Session& s,Catalog& p):s(s),p(p),state(p.settings.at("facial_bakes")) {}
    Doc& load(const Path& f) {
        if (docs.contains(f)) return docs.at(f);
        auto bytes=read(f);
        require(p.watch(f)==digest(bytes),"Source changed during scan. Please rescan.");
        Doc doc;
        require(doc.load_buffer(bytes.data(),bytes.size()),"Invalid XML in "+utf(f));
        return docs.emplace(f,std::move(doc)).first->second;
    }
    void verify(const Path& f) {
        if (verified.contains(f)) return;
        if (auto hash=p.watch(binary(f));!hash.is_null()) {
            Doc back;
            auto bytes=read(binary(f));
            require(hash==digest(bytes),"Runtime resource changed during bake.");
            loadLsf(bytes,back);
            require(sameResources(load(f),back),"Reconcile source and runtime resources before baking "+relativeName(p,f));
        }
        verified.insert(f);
    }
    void resolve(const string& speaker) {
        auto& h=heads[speaker];
        auto find=[&](string kind,string key) {
            auto& resources=index[{kind,key}];
            require(resources.size()==1,"Expected one owned "+kind+" for "+key);
            h.inputs.insert(resources.front().file);
            return resources.front();
        };
        string key=speaker,visual;
        std::set<string> seen;
        while (!key.empty() && seen.insert(key).second) {
            auto n=find("actor",key).node;
            visual=get(n,"CharacterVisualResourceID");
            if (!visual.empty()) break;
            key=get(n,"TemplateName");
            if (key.empty()) key=get(n,"ParentTemplateId");
        }
        require(!visual.empty(),"No fixed character visual for "+speaker);
        auto v=find("visual",visual).node;
        for (auto n:v.select_nodes(".//node")) {
            if (get(n.node(),"Slot")=="Head" && field(n.node(),"VisualResource")) {
                require(h.id.empty(),"Multiple fixed heads.");
                h.id=needed(n.node(),"VisualResource");
            }
        }
        h.asset=find("head",h.id);
        h.source=needed(h.asset.node,"SourceFile");
        h.skeleton=needed(h.asset.node,"SkeletonResource");
    }
    void catalog() {
        for (auto base:{p.mod/"Globals",p.pub/"RootTemplates",p.pub/"Content"}) {
            if (!fs::is_directory(base)) continue;
            for (auto& entry:fs::recursive_directory_iterator(base)) {
                auto f=entry.path();
                if (f.extension()!=".lsx" || !entry.is_regular_file()) continue;
                s.check();
                auto& doc=load(f);
                auto collect=[&](string kind,const char* query) {
                    for (auto r:doc.select_nodes(query)) {
                        auto n=r.node();
                        if (kind=="head" && get(n,"Slot")!="Head") continue;
                        auto id=get(n,kind=="actor"?"MapKey":"ID");
                        if (!id.empty()) index[{kind,id}].push_back({f,n});
                    }
                };
                collect("actor","//node[@id='GameObjects']");
                collect("visual","/save/region[@id='CharacterVisualBank']/node/children/node");
                collect("head","/save/region[@id='VisualBank']/node/children/node");
            }
        }
        for (auto& [code,line]:p.lines.items()) {
            string speaker=line.at("speaker");
            if (speaker=="NARRATOR" || !line.at("exists").get<bool>()) continue;
            if (!heads.contains(speaker)) {
                try { resolve(speaker); }
                catch (const std::exception& ex) { heads[speaker].error=ex.what(); }
            }
            std::set<string> scenes;
            for (auto& ref:line.at("refs")) if (!ref.at("timeline").empty() && ref.at("timeline")!="")
                scenes.insert(ref.at("scene").get<string>());
            string text=line.at("text");
            size_t pos=0;
            for (int n=0;n<100 && pos<text.size();n++) {
                do { ++pos; } while (pos<text.size() && (text[pos]&0xc0)==0x80);
            }
            for (auto& name:scenes) rows.push_back({{"scene",name},{"code",code},{"speaker",speaker},
                {"name",p.people.at(speaker).at("name")},{"text",text.substr(0,pos)},{"head",heads[speaker].source},{"skeleton",heads[speaker].skeleton}});
        }
        std::sort(rows.begin(),rows.end(),[](const Json& a,const Json& b){
            for (auto key:{"scene","name","code"}) if (a.at(key)!=b.at(key)) return a.at(key)<b.at(key);
            return false;
        });
        require(!rows.empty(),"No cinematic speaker cues. Check dialogue and timeline assets.");
    }
    Path bankFile(const Json& record) {
        return p.pub/"Content/Assets/Characters/[PAK]_DVM_Facial"/("DVM_Head_"+compact(record.at("id"))+".lsx");
    }
    void checkBank(const Json& r) {
        auto bank=bankFile(r);
        for (auto& f:{bank,binary(bank)})
            require(p.watch(f)==r.value(utf(f.extension()),Json(nullptr)),"Generated bank changed. Restore "+utf(f.filename()));
    }
    std::pair<Path,string> model(const string& source) {
        auto f=path(source);
        require(source.starts_with("Generated/Public/") && source.find("..")==string::npos &&
                source.find_first_of(":\\")==string::npos && !_wcsicmp(f.extension().c_str(),L".GR2"),"Unsupported head path.");
        if (!models.contains(source)) {
            auto token=to_string(++transferId);
            auto& result=models[source];
            auto file=p.root/f;
            if (fs::is_regular_file(file)) {
                require(inside(file,p.root),"Model outside project.");
                result={file,p.watch(file).get<string>()};
            } else {
                s.report("head","Checking head model…",{{"source",source},{"token",token}});
                auto reply=s.receive("model"+token);
                file=s.root/("head"+token+".bin");
                require(fs::is_regular_file(file) && inside(file,s.root),"Head model unavailable.");
                auto hash=sha(file);
                require(reply.at("hash")==hash,"Head model unavailable.");
                result={file,hash};
            }
        }
        require(!models.at(source).first.empty(),"Head model unavailable.");
        return models.at(source);
    }
    std::pair<Path,string> registeredSkeleton(const Head& h) {
        if (!skeletons.contains(h.skeleton)) {
            auto token=to_string(++transferId);
            s.report("head","Checking registered head skeleton...",{{"source",h.source},{"skeleton",h.skeleton},{"token",token}});
            auto reply=s.receive("model"+token);
            auto file=s.root/("head"+token+".bin");
            require(fs::is_regular_file(file) && inside(file,s.root),"Registered head skeleton unavailable.");
            auto hash=sha(file);
            require(reply.at("hash")==hash,"Registered skeleton changed during transfer.");
            skeletons.emplace(h.skeleton,std::make_pair(file,hash));
        }
        return skeletons.at(h.skeleton);
    }
    Path timeline(const Json& ref) {
        string name=ref.at("scene");
        require(p.timelinePaths.contains(name),"Unresolved timeline for "+name);
        Path f=p.timelinePaths.at(name);
        require(fs::is_regular_file(f),"Editable LSX required for "+utf(f.filename()));
        if (!timelines.contains(f)) timelines.try_emplace(f,load(f));
        return f;
    }
    void inspect(const string& code) {
        const auto& line=p.lines.at(code);
        for (auto& x:p.settings.at("excluded")) require(x!=code,"Excluded recording.");
        require(line.at("error")=="" && line.at("exists")==true && line.at("dirty")==false && line.at("status")!="Outdated",
                line.at("error")==""?"Needs a current published recording.":line.at("error").get<string>());
        auto& h=heads.at(line.at("speaker").get<string>());
        require(h.error.empty(),h.error);
        Json rec=Json::object(),uses=Json::object();
        Path wem=path(line.at("wem")),installed;
        bool bound=false;
        if (state.contains(h.id)) {
            auto& prior=state.at(h.id);
            require(prior.at("skeleton")==h.skeleton,"Head skeleton changed.");
            if (!checked.contains(h.id)) { checkBank(prior); checked.insert(h.id); }
            rec=prior.at("clips").value(utf(wem.stem()),Json::object());
            uses=prior.at("uses");
            for (auto n:h.asset.node.child("children").children("node"))
                if (string(n.attribute("id").value())=="AnimationWaterfall" && prior.at("id")==get(n,"Object")) bound=true;
        }
        bool exists=false;
        if (!rec.empty()) {
            installed=p.root/path(rec.at("path"));
            auto stamp=p.watch(installed);
            exists=!stamp.is_null();
            require(!exists || stamp==rec.at("sha"),"Generated clip edited outside the baker.");
        }
        Item item{};
        std::vector<Window> windows;
        std::set<Json> routes;
        for (auto& ref:line.at("refs")) {
            if (!ref.at("timeline").is_string() || ref.at("timeline")=="" || (!scene.empty() && ref.at("scene")!=scene)) continue;
            auto f=timeline(ref);
            auto w=timelines.at(f).track(ref,rec.value("short",""),uses,bound,false);
            bound=bound && fs::is_regular_file(binary(f));
            for (auto& prev:slots[w.slot]) require(!prev.overlaps(w),"Overlapping voice cues in "+std::get<0>(w.slot));
            for (auto& prev:windows) require(!prev.overlaps(w),"Overlapping voice cues in "+std::get<0>(w.slot));
            windows.push_back(w);
            item.limit=std::min(item.limit,w.end-w.start);
            item.refs.push_back(ref);
            routes.insert(Json::array({ref.at("timeline"),line.at("handle")}));
        }
        require(!windows.empty(),"No cinematic uses for "+code);
        if (mode=="missing" && exists && bound) { ++existing; return; }
        auto [file,hash]=model(h.source);
        item.head=&h;
        item.model=file;
        auto [base,baseHash]=registeredSkeleton(h);
        require(hash!=baseHash,"Expected registered skeleton data. Update the lip sync exporter.");
        item.base=base;
        item.signature={line.at("stamp"),hash,h.skeleton,baseHash,"native-head-auto-v3","mixer-v1"};
        bool same=!rec.empty() && rec.at("signature")==item.signature;
        if (!rec.empty() && !same)
            for (auto& route:rec.at("routes")) require(routes.contains(route),"Changed shared recording requires Actor or Entire Mod scope.");
        if (mode=="changed" && exists && bound && same) { ++current; return; }
        require(!(exists && mode=="missing" && !same),"Changed recording needs New and changed mode.");
        Json key={"pinned-wem-v2",utf(p.root),p.settings.at("last_bake"),mode,h.id,utf(wem.filename()),item.signature,rec.value("id",Json(nullptr))};
        // Match the legacy Python json.dumps separators for interrupted batches.
        auto raw=key.dump(-1,' ',true);
        string spaced;
        bool quoted=false,escaped=false;
        for (auto c:raw) {
            spaced+=c;
            if (!escaped && c=='"') quoted=!quoted;
            if (c==',' && !quoted) spaced+=' ';
            escaped=c=='\\' && !escaped;
        }
        auto token=digest(spaced);
        item.marker=p.home/"Resume"/(token+".json");
        item.clip=p.home/"Resume"/(token+".GR2");
        require(inside(item.marker,p.home) && inside(item.clip,p.home),"Invalid resume cache path.");
        if (fs::is_regular_file(item.marker) && fs::is_regular_file(item.clip)) {
            try {
                auto saved=Json::parse(read(item.marker));
                if (saved.at("signature")==item.signature && saved.at("head")==h.id &&
                    saved.at("sha")==sha(item.clip) && (rec.empty() || saved.at("id")==rec.at("id"))) {
                    compact(saved.at("id"));
                    item.ready=saved;
                    ++resumed;
                }
            } catch (const std::exception&) {}
        }
        if (!item.ready.is_object() && exists && mode!="rebuild" && same) {
            item.ready=rec;
            item.clip=installed;
        }
        item.id=item.ready.is_object()?item.ready.at("id").get<string>():rec.value("id",guid());
        pending.emplace(code,std::move(item));
        for (auto& w:windows) slots[w.slot].push_back(w);
    }
    void plan(const Json& choice) {
        std::map<string,std::vector<string>> scopes={
            {"recording",{"scene","speaker","code"}},{"pair",{"scene","speaker"}},
            {"dialogue",{"scene"}},{"actor",{"speaker"}},{"mod",{}}};
        auto keys=scopes.at(choice.at("scope").get<string>());
        mode=choice.at("mode");
        require(mode=="changed" || mode=="missing" || mode=="rebuild","Unknown processing mode.");
        if (!keys.empty() && keys[0]=="scene") scene=choice.at("scene");
        std::set<string> scenes,actors,codes;
        fs::create_directories(p.home/"Resume");
        for (auto& r:rows) {
            if (!std::all_of(keys.begin(),keys.end(),[&](const string& k){return r.at(k)==choice.at(k);})) continue;
            scenes.insert(r.at("scene").get<string>());
            actors.insert(r.at("speaker").get<string>());
            string code=r.at("code");
            if (!codes.insert(code).second) continue;
            s.check();
            try { inspect(code); }
            catch (const std::exception& e) { skips.push_back(code+" — "+e.what()); }
        }
        require(!codes.empty(),"No matching recording. Scan the project again.");
        Json counts={{"dialogues",scenes.size()},{"actors",actors.size()},{"recordings",codes.size()},
                     {"current",current},{"existing",existing},{"pending",pending.size()},{"skipped",skips.size()},{"resumed",resumed}};
        string msg=to_string(scenes.size())+" dialogue(s) · "+to_string(actors.size())+" actor(s) · "+to_string(codes.size())+" recording(s)\n"+
            to_string(current)+" current · "+to_string(existing)+" already present · "+to_string(pending.size())+" pending ("+
            to_string(resumed)+" saved) · "+to_string(skips.size())+" skipped";
        s.report("summary",msg,{{"counts",counts},{"notes",skips}});
    }
    void capture() {
        std::map<Path,Json> rigs;
        size_t count=0,total=pending.size();
        auto start=GetTickCount64();
        for (auto it=pending.begin();it!=pending.end();) {
            auto& [code,item]=*it;
            auto& line=p.lines.at(code);
            auto& h=*item.head;
            s.check();
            auto elapsed=(GetTickCount64()-start)/1000;
            auto eta=count?to_string(elapsed*(total-count)/count)+"s":"estimating";
            string name=p.people.at(line.at("speaker").get<string>()).at("name");
            s.report("working",string(item.ready.is_object()?"Reusing ":"Baking ")+to_string(count+1)+"/"+to_string(total)+
                     " · elapsed "+to_string(elapsed)+"s · remaining "+eta+"\n"+item.refs.at(0).at("scene").get<string>()+" · "+name+" · "+code);
            ++count;
            try {
                if (!item.ready.is_object()) {
                    if (!rigs.contains(item.base)) rigs.emplace(item.base,headRig(item.base));
                    Capture c(s);
                    auto meta=c.wait(p,line,h.source,item.signature.at(1),h.skeleton,item.signature.at(3));
                    auto data=c.compose(rigs.at(item.base),meta);
                    s.check();
                    auto bytes=makeClip("DVM_"+compact(item.id),data);
                    require(item.signature.at(0)==sha(path(line.at("wem"))),"Recording changed during capture. Scan again.");
                    require(item.signature.at(1)==sha(item.model),"Head changed during capture.");
                    item.ready={{"id",item.id},{"signature",item.signature},{"head",h.id},{"sha",digest(bytes)},
                                {"duration",data.at("times").back()},{"pcm",meta.at("pcm")}};
                    write(item.clip,bytes);
                    write(item.marker,item.ready.dump());
                }
                require(item.ready.at("duration").get<double>()<=item.limit+.025,"Voice window too short. Update timings first.");
                ++it;
            } catch (const std::exception& e) {
                s.check();
                skips.push_back(code+" — "+e.what());
                it=pending.erase(it);
            }
        }
    }
    void finish() {
        for (auto& [code,item]:pending) {
            std::error_code err;
            fs::remove(item.marker,err);
            fs::remove(Path(item.marker).replace_extension(".GR2"),err);
        }
    }
    void emptySummary() {
        s.report("summary","No files changed. Review skipped recordings.",{{"counts",{{"pending",0}}},{"notes",skips}});
        while (true) { s.check(); Sleep(250); }
    }
    void prepare() {
        Path config=p.mod/"CinematicA2F.json";
        Json conf;
        if (!p.watch(config).is_null()) {
            conf=Json::parse(read(config));
            require(conf.at("version")==1,"Unsupported preview configuration.");
        }
        auto oldConf=conf;
        std::set<Json> scope;
        std::set<string> cues;
        for (auto& [code,item]:pending) {
            s.check();
            auto& line=p.lines.at(code);
            auto& h=*item.head;
            for (auto& f:h.inputs) verify(f);
            edited.insert(h.asset.file);
            Path wem=path(line.at("wem"));
            require(p.watch(wem)==line.at("stamp"),"Recording changed. Rescan "+code);
            p.watch(p.bank/(compact(line.at("speaker"))+".lsf"));
            auto& record=state[h.id];
            if (record.is_null()) record={{"id",guid()},{"clips",Json::object()},{"uses",Json::object()},{"skeleton",h.skeleton}};
            auto parent=children(h.asset.node);
            Node last;
            int links=0;
            for (auto n:parent.children("node")) if (string(n.attribute("id").value())=="AnimationWaterfall") {
                if (record.at("id")==get(n,"Object")) ++links;
                last=n;
            }
            require(links<=1,"Duplicate head waterfall.");
            if (!links) {
                auto n=last?parent.insert_child_after("node",last):parent.append_child("node");
                n.append_attribute("id")="AnimationWaterfall";
                put(n,"Object",record.at("id"));
            }
            auto& rec=record.at("clips")[utf(wem.stem())];
            if (rec.is_null()) rec={{"id",item.id},{"short",guid()},{"routes",Json::array()}};
            require(rec.at("id")==item.id,"Selection changed during capture. Rescan "+code);
            auto target=p.pub/"Assets/Characters/_Anims/Lipsync"/("DVM_"+compact(item.id)+".GR2");
            auto stamp=p.watch(target);
            require(stamp.is_null() || stamp==rec.value("sha",Json(nullptr)),"Modified generated clip "+utf(target.filename()));
            rec["path"]=relativeName(p,target);
            for (auto key:{"sha","signature","duration","pcm"}) rec[key]=item.ready.at(key);
            auto bytes=read(item.clip);
            require(rec.at("sha")==digest(bytes),"Completed clip changed. Rescan "+code);
            p.stage(target,bytes);
            auto routes=rec.at("routes").get<std::set<Json>>();
            for (auto& ref:item.refs) {
                string sceneName=ref.at("scene");
                for (auto& f:p.timelineInputs[sceneName]) p.watch(f);
                auto f=timeline(ref);
                verify(f);
                edited.insert(f);
                auto& tl=timelines.at(f);
                auto voice=tl.voices.at(ref.at("node").get<string>()).at(0);
                require(cues.insert(needed(voice,"ID")).second,"Multiple takes target the same voice cue.");
                bool bound=false;
                auto w=tl.track(ref,rec.at("short"),record.at("uses"),bound,true);
                require(rec.at("duration").get<double>()<=w.end-w.start+.025,"Voice window too short for "+code);
                auto route=Json::array({ref.at("timeline"),line.at("handle")});
                routes.insert(route);
                scope.insert(route);
                if (!conf.is_null()) for (auto& t:conf.at("timelines")) {
                    string tid=t.at("id"),rid=ref.at("timeline");
                    if (_stricmp(tid.c_str(),rid.c_str())) continue;
                    auto& skip=t["exclude_lines"];
                    if (std::find(skip.begin(),skip.end(),line.at("handle"))==skip.end()) skip.push_back(line.at("handle"));
                }
            }
            rec["routes"]=routes;
        }
        for (auto& [name,file]:models) if (!file.first.empty())
            require(sha(file.first)==file.second,"Head changed during bake.");
        if (!conf.is_null()) {
            for (auto& [code,line]:p.lines.items()) if (!pending.contains(code))
                for (auto& ref:line.at("refs"))
                    require(!scope.contains(Json::array({ref.at("timeline"),line.at("handle")})),
                            "Select all uses of shared preview handle "+line.at("handle").get<string>());
            if (oldConf!=conf) p.stage(config,conf.dump(2));
        }
        std::map<Path,Json*> banks;
        for (auto& r:state) {
            checkBank(r);
            auto f=bankFile(r);
            banks[f]=&r;
            makeBank(docs[f],r,utf(f.stem()));
            edited.insert(f);
        }
        auto pairs=p.settings.at("facial_verified");
        for (auto& f:edited) {
            s.check();
            auto& doc=docs.at(f);
            string source="<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"+xml(doc);
            auto bin=binary(f);
            auto key=relativeName(p,f);
            auto stamp=p.watch(bin);
            auto hash=digest(source);
            if (!stamp.is_null() && p.watch(f)==hash && pairs.contains(key) && pairs.at(key)==Json::array({hash,stamp})) continue;
            auto bytes=compileLsf(doc);
            Doc back;
            loadLsf(bytes,back);
            require(sameResources(doc,back),"LSF verification failed for "+key);
            p.stage(f,source);
            p.stage(bin,bytes);
            auto binHash=digest(bytes);
            pairs[key]=Json::array({hash,binHash});
            if (banks.contains(f)) {
                (*banks[f])[".lsx"]=hash;
                (*banks[f])[".lsf"]=binHash;
            }
        }
        s.check();
        if (p.staged.empty()) {
            finish();
            if (!skips.empty()) emptySummary();
            s.report("done","Rebuilt clips match the installed files. No changes needed.");
            return;
        }
        Json files=Json::array(),notes=skips;
        for (auto& [f,bytes]:p.staged) files.push_back(relativeName(p,f));
        notes.push_back(to_string(cues.size())+" native facial cues. Restart BG3 after publishing.");
        s.report("review",to_string(pending.size())+" recording(s) · "+to_string(files.size())+" changed file(s) · "+
                 to_string(skips.size())+" skipped",{{"files",files},{"notes",notes}});
        s.confirm("publish");
        s.report("publishing","Installing verified assets and backups…");
        auto count=p.publish(s,state,pairs);
        finish();
        s.report("done","Published "+to_string(count)+" files. Restart BG3 before testing native playback.");
    }
    void run() {
        catalog();
        bool undo=p.settings.at("last_bake")!="";
        s.report("select","Choose the scope and check the selection before baking.",{{"rows",rows},{"undo",undo},{"project",utf(p.root)}});
        auto choice=s.receive("select");
        if (choice.value("undo",false) && undo) {
            s.report("review","Undo the latest facial bake? Edited files block restoration.",
                     {{"files",Json::array({"Restore previous assets for "+p.ns})}});
            s.confirm("publish");
            s.report("publishing","Restoring previous assets…");
            auto count=p.undo(s);
            s.report("done","Restored "+to_string(count)+" files. Restart BG3 to load the changes.");
            return;
        }
        s.report("working","Checking recordings, models and facial tracks…");
        plan(choice);
        s.confirm("begin");
        if (pending.empty()) throw Cancelled{};
        capture();
        s.check();
        if (pending.empty()) emptySummary();
        s.report("working","Compiling and checking native assets…");
        prepare();
    }
};
}
void batch(Session& s,Catalog& p) { Batch(s,p).run(); }
}
