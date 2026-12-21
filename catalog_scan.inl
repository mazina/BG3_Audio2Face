
namespace {
using Node=pugi::xml_node;
string attr(Node n,const char* key,const char* field="value"){
    return n.find_child_by_attribute("attribute","id",key).attribute(field).value();
}
pugi::xml_document resource(Catalog& p,const Path& f){
    auto hash=p.watch(f);
    auto bytes=read(f);
    if(hash!=digest(bytes))throw runtime_error("Resource changed: "+utf(f));
    pugi::xml_document doc;
    if(lower(utf(f.extension()))==".lsf")loadLsf(bytes,doc);
    else if(!doc.load_buffer(bytes.data(),bytes.size()))throw runtime_error("Invalid XML: "+utf(f));
    return doc;
}
using Lookup=map<string,string>;
Lookup localization(Catalog& p,Path f){
    Lookup lookup;
    if(!fs::exists(f))return lookup;
    if(f.extension()==".xml"){
        auto doc=resource(p,f);
        for(auto e:doc.document_element().children()){
            string value;
            for(auto t:e.select_nodes(".//text()"))value+=t.node().value();
            lookup[e.attribute("contentuid").value()]=trim(value);
        }
        return lookup;
    }
    p.watch(f);
    auto bytes=read(f);
    auto u32=[&](size_t i){
        uint32_t value;
        if(i+4>bytes.size())throw runtime_error("Truncated localization");
        memcpy(&value,bytes.data()+i,4);return value;
    };
    size_t n=u32(4),off=u32(8);
    if(!bytes.starts_with("LOCA")||off<12+70*n||off>bytes.size())throw runtime_error("Invalid localization");
    for(size_t i=12;i<12+70*n;i+=70){
        auto len=u32(i+66);
        if(!len||off+len>bytes.size())throw runtime_error("Invalid text length");
        auto h=bytes.substr(i,64);h.resize(strnlen(h.c_str(),64));
        lookup[h]=trim(bytes.substr(off,len-1));off+=len;
    }
    return lookup;
}
Json graphNode(Node n,int depth=0){
    if(depth>128)throw runtime_error("Nested dialogue too deep");
    Json out=Json::object();
    for(auto a:n.children("attribute")){
        auto field=a.attribute("handle")?"handle":"value";
        out[a.attribute("id").value()]={{field,a.attribute(field).value()}};
    }
    for(auto c:n.child("children").children("node"))
        out[c.attribute("id").value()].push_back(graphNode(c,depth+1));
    return out;
}
string value(const Json& j,const string& key){
    if(!j.contains(key)||!j.at(key).contains("value"))return {};
    auto& v=j.at(key).at("value");
    return v.is_string()?v.get<string>():v.dump();
}
const Json& children(const Json& j,const string& name){
    static const Json empty=Json::array();
    return j.contains(name)?j.at(name):empty;
}
struct Graph{
    string uuid,timeline;
    using Row=std::array<string,4>;
    vector<Row> rows;
    auto signature() const{auto sorted=rows;std::sort(sorted.begin(),sorted.end());return std::make_tuple(uuid,timeline,sorted);}
    Graph()=default;
    explicit Graph(const Json& g):uuid(value(g,"UUID")),timeline(value(g,"TimelineId")){
        Lookup slots;
        for(auto& group:children(g,"speakerlist"))for(auto& sp:children(group,"speaker"))
            slots[value(sp,"index")]=value(sp,"list");
        for(auto& group:children(g,"nodes"))for(auto& node:children(group,"node")){
            auto speaker=slots[value(node,"speaker")];
            for(auto& a:children(node,"TaggedTexts"))for(auto& b:children(a,"TaggedText"))
                for(auto& c:children(b,"TagTexts"))for(auto& l:children(c,"TagText"))
                    if(l.contains("TagText"))rows.push_back({speaker,value(node,"UUID"),l.at("TagText").value("handle",""),value(l,"LineId")});
        }
    }
};
vector<Path> files(const Path& dir){
    vector<Path> ret;
    if(fs::is_directory(dir))for(auto& e:fs::recursive_directory_iterator(dir))
        if(e.is_regular_file())ret.push_back(e.path());
    std::sort(ret.begin(),ret.end());
    return ret;
}
void timelines(Catalog& p,Session& s,Lookup& scenes){
    map<string,set<string>> banks;
    map<string,vector<Path>> inputs;
    for(auto f:files(p.pub/"Content/Generated")){
        s.check();
        auto ext=lower(utf(f.extension()));
        if(ext!=".lsf"&&ext!=".lsx")continue;
        auto doc=resource(p,f);
        for(auto item:doc.select_nodes("//node[@id='Resource']")){
            auto key=id(attr(item.node(),"ID")),source=attr(item.node(),"SourceFile");
            if(key.empty()||source.empty())continue;
            std::replace(source.begin(),source.end(),'\\','/');
            banks[key].insert(source);
            for(auto suffix:{".lsx",".lsf"})inputs[key].push_back(Path(f).replace_extension(suffix));
        }
    }
    auto folder=p.pub/"Timeline/Generated";
    for(auto& [scene,key]:scenes){
        if(key.empty())continue;
        p.timelineInputs[scene]=inputs[key];
        auto& choices=banks[key];
        if(choices.size()>1)continue;
        auto target=folder/path(scene+".lsx");
        if(!choices.empty()){
            auto f=path(*choices.begin());
            if(f.has_root_path()||f.lexically_normal()!=f||(f.extension()!=".lsx"&&f.extension()!=".lsf"))continue;
            target=p.root/f.replace_extension(".lsx");
        }
        if(inside(target,folder)&&inside(target,p.root)&&inside(Path(target).replace_extension(".lsf"),folder))
            p.timelinePaths[scene]=target;
    }
}
using Key=std::pair<string,string>;
struct Scan {
    map<Key,Json> found;
    vector<Key> order;
    set<string> blocked,items;
    Lookup names,scenes;
    map<Key,std::pair<string,double>> banks;
    void graphs(Session& s,Catalog& p){
        auto story=p.mod/"Story";
        set<string> scenesList;
        for(auto name:{"Dialogs","DialogsBinary"}){
            auto dir=story/name;
            for(auto f:files(dir)){
                if(lower(utf(f.extension()))!=(dir.filename()=="Dialogs"?".lsj":".lsf")||utf(f.filename()).starts_with("Unsaved-AutoSave-"))continue;
                auto scene=rel(f.replace_extension(),dir);
                if(lower("/"+scene+"/").find("/recovered/")==string::npos)scenesList.insert(scene);
            }
        }
        if(scenesList.empty())throw runtime_error("No native dialogues in Story/Dialogs or Story/DialogsBinary.");
        const std::regex uuid("[a-f0-9]{8}(-[a-f0-9]{4}){3}-[a-f0-9]{12}"),handle("h[0-9a-fg]{36}");
        for(auto& scene:scenesList){
            s.check();
            auto source=story/"Dialogs"/path(scene+".lsj"),bin=story/"DialogsBinary"/path(scene+".lsf");
            Graph binary,g;
            if(fs::is_regular_file(bin)){
                auto doc=resource(p,bin);
                auto root=doc.select_node("//region[@id='dialog']/node").node();
                if(!root)throw runtime_error("Invalid compiled dialogue: "+scene);
                binary=Graph(graphNode(root));
            }
            if(fs::is_regular_file(source)){
                p.watch(source);
                g=Graph(Json::parse(read(source)).at("save").at("regions").at("dialog"));
            }else g=binary;
            if(!fs::exists(bin)||g.signature()!=binary.signature())blocked.insert(scene);
            scenes[scene]=id(g.timeline);
            for(auto& [actor,node,h,line]:g.rows){
                auto speaker=id(actor);
                if(speaker=="e0d1ff71-04a8-4340-ae64-9684d846eb83"||items.contains(speaker)||
                   !std::regex_match(speaker,uuid)||!std::regex_match(h,handle))continue;
                Key key{speaker,h};
                if(!found.contains(key))order.push_back(key);
                found[key].push_back({{"scene",scene},{"node",node},{"line_id",line},{"timeline",g.timeline}});
            }
        }
        timelines(p,s,scenes);
    }
    void voices(Catalog& p,Session& s){
        set<string> seen;
        for(auto& [speaker,h]:order){
            if(!seen.insert(speaker).second)continue;
            s.check();
            auto file=p.bank/(compact(speaker)+".lsf");
            if(!fs::is_regular_file(file))continue;
            auto doc=resource(p,file);
            auto nodes=doc.select_nodes("//node[@id='VoiceSpeakerMetaData']");
            if(nodes.size()!=1||id(attr(nodes.first().node(),"MapKey"))!=speaker)continue;
            for(auto n:doc.select_nodes("//node[@id='VoiceTextMetaData']")){
                auto handle=attr(n.node(),"MapKey");
                auto v=n.node().child("children").child("node");
                if(!banks.emplace(Key{speaker,handle},std::make_pair(attr(v,"Source"),std::stod(attr(v,"Length")))).second)
                    throw runtime_error("Duplicate voice reference "+handle);
            }
        }
    }
    void scan(Session& s,Catalog& p){
        p.bank=p.mod/"Localization/English/Soundbanks";
        auto eng=p.bank.parent_path();
        auto text=localization(p,eng/"english.xml"),live=localization(p,eng/"english.loca");
        if(!fs::exists(eng/"english.xml"))text=live;
        if(!fs::exists(eng/"english.loca"))live=text;
        auto profile=p.mod/"CharacterProfiles.json";
        if(fs::exists(profile)){
            auto data=Json::parse(read(profile));
            for(auto& row:data["records"])for(auto& a:row["actors"])names[id(a.get<string>())]=row.at("name").get<string>();
        }
        vector<Path> actors;
        for(auto& f:files(p.mod/"Levels")){
            if(lower(utf(f.extension()))!=".lsf")continue;
            auto type=lower(utf(f.parent_path().filename()));
            if(type=="items")items.insert(lower(utf(f.stem())));
            if(type=="characters")actors.push_back(f);
        }
        graphs(s,p); voices(p,s);
        set<string> speakers;
        for(auto& k:order)speakers.insert(k.first);
        for(auto& f:actors){
            auto key=lower(utf(f.stem()));
            if(!speakers.contains(key)||names.contains(key))continue;
            auto doc=resource(p,f);
            for(auto n:doc.select_nodes("//node[@id='GameObjects']")){
                if(id(attr(n.node(),"MapKey"))!=key)continue;
                auto label=text[attr(n.node(),"DisplayName","handle")];
                names[key]=label.empty()?attr(n.node(),"Name"):label;
            }
        }
        Db db(p.home/"Recordings.sqlite3");
        db.sql("begin immediate");
        db.sql("create table if not exists lines(code text primary key,speaker text,handle text,text text,active integer,direction text default '',approved integer,deployed text,baseline text,unique(speaker,handle))");
        db.sql("create table if not exists people(speaker text primary key,name text,actor text default '',brief text default '',pronunciation text default '',profile text default '')");
        db.sql("create table if not exists takes(id integer primary key,code text references lines(code),source text,path text,text text,kind text,sha text,details text,created text default current_timestamp,unique(code,sha,text,kind))");
        p.settings=db.settings();
        auto cast=p.settings.value("cast",Json::object());
        db.sql("update lines set active=0");
        set<string> used;
        for(auto& row:db.sql("select code from lines"))used.insert(lower(row[0]));
        map<string,int> seq;
        for(auto& key:order){
            s.check();
            auto& [speaker,h]=key;
            auto& refs=found.at(key);
            auto role=cast.value(speaker,Json::object());
            auto label=role.value("Character","");
            if(label.empty())label=names[speaker];
            if(label.empty()){
                label=refs.at(0).at("scene").get<string>();
                std::replace(label.begin(),label.end(),'_',' ');
            }
            db.sql("insert or ignore into people(speaker,name,brief,profile) values(?,?,?,?)",
                {speaker,label,role.value("Direction",""),role.value("ProfileID","")});
            auto t=text[h];
            auto rows=db.sql("select code,baseline,deployed,approved from lines where speaker=? and handle=?",{speaker,h});
            string code,baseline=t,deployed,approved;
            if(!rows.empty()){
                auto& row=rows.front();code=row[0];baseline=row[1];deployed=row[2];approved=row[3];
                db.sql("update lines set active=1,text=? where code=?",{t,code});
            }else{
                static const std::regex unsafe("[^A-Za-z0-9_-]+"),ends("^_+|_+$");
                auto safe=std::regex_replace(std::regex_replace(label,unsafe,"_"),ends,"");
                auto prefix=(safe.empty()?string("Speaker"):safe.substr(0,20))+"_"+compact(speaker).substr(0,6)+"_";
                std::transform(prefix.begin(),prefix.end(),prefix.begin(),::toupper);
                do{
                    auto num=std::to_string(++seq[speaker]);
                    code=prefix+string(num.size()<3?3-num.size():0,'0')+num;
                }while(!used.insert(lower(code)).second);
                db.sql("insert into lines(code,speaker,handle,text,active,baseline) values(?,?,?,?,1,?)",{code,speaker,h,t,t});
            }
            string stem="v"+compact(speaker)+"_"+h;
            auto wem=p.bank/(stem+".wem");
            bool exists=fs::is_regular_file(wem)&&fs::file_size(wem)>64;
            auto hash=exists?p.watch(wem):Json(nullptr);
            auto entry=banks.find(key);
            string err,status="Existing";
            if(t.empty()||live[h]!=t)err="Missing or uncompiled English text";
            else if(std::any_of(refs.begin(),refs.end(),[&](const Json& ref){return blocked.contains(ref.at("scene").get<string>());}))err="Dialogue source and binary differ";
            else if(entry!=banks.end()&&entry->second.first!=stem&&entry->second.first!=stem+".wem")err="Nonstandard voice source";
            else if(exists&&entry==banks.end())err="WEM has no registration";
            else if(!exists&&entry!=banks.end())err="Registered WEM missing";
            bool dirty=false;
            auto takes=db.sql("select id,text,path,sha from takes where code=?",{code});
            auto take=std::find_if(takes.begin(),takes.end(),[&](auto& row){return row[0]==approved;});
            if(take!=takes.end()){
                if((*take)[1]!=t)status="Outdated";
                else if(stamp(path((*take)[2]))!=(*take)[3])err="Approved source is missing or changed";
                else if(!deployed.empty()&&hash!=deployed)err="Game audio changed outside this project";
                else dirty=!exists||hash!=deployed;
            }else if((!takes.empty()||exists&&baseline!=t)&&std::none_of(takes.begin(),takes.end(),[&](auto& row){return row[1]==t;}))status="Outdated";
            p.lines[code]={{"code",code},{"refs",refs},{"speaker",speaker},{"handle",h},{"text",t},{"exists",exists},
                {"wem",utf(wem)},{"stamp",hash},{"error",err},{"status",status},{"dirty",dirty},
                {"seconds",entry==banks.end()?Json(nullptr):Json(entry->second.second)}};
        }
        for(auto& row:db.sql("select speaker,name from people"))p.people[row[0]]={{"name",row[1]}};
        db.sql("commit");
    }
};
}
void dialogue(Session& s,const Project& project){
    Catalog p;
    static_cast<Project&>(p)=project;
    s.report("working","Reading dialogue, speaker and recording metadata…");
    p.home=workspace(s,p);
    Scan{}.scan(s,p);
    batch(s,p);
}
}
