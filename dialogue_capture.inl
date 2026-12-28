// The MazzleLib client owns visual sampling. The worker only exchanges files.
struct Capture {
    Session& s;
    Path mail;
    string id;
    Json request;
    HANDLE lock=INVALID_HANDLE_VALUE;
    bool active=false;

    Capture(Session& session) : s(session),mail(s.root.parent_path()),id(compact(guid())) {
        lock=CreateFileW((mail/"capture.lock").c_str(),GENERIC_READ|GENERIC_WRITE,0,
                         nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        require(lock!=INVALID_HANDLE_VALUE,"Another authoring session is capturing a recording.");
    }
    Json result() {
        try { return Json::parse(read(mail/"result.json")); }
        catch (const std::exception&) { return nullptr; }
    }
    ~Capture() {
        try {
            if (!request.is_null() && Json::parse(read(mail/"request.json")).at("id")==id) {
                request["cancel"]=true;
                write(mail/"request.json",request.dump());
                for (int i=0;active && i<30;i++) {
                    auto r=result();
                    if (r.is_object() && r.value("id","")==id &&
                        (r["state"]=="ready"||r["state"]=="cancelled"||r["state"]=="failed")) break;
                    Sleep(50);
                }
            }
            for (auto& entry:fs::directory_iterator(mail)) {
                auto name=utf(entry.path().filename());
                if (name.starts_with(id+"-") && name.ends_with(".json") && entry.is_regular_file()) {
                    std::error_code ec;
                    fs::remove(entry.path(),ec);
                }
            }
        } catch (...) {}
        CloseHandle(lock);
    }
    Json wait(const Project& p,const Json& line,const string& source,const string& hash,const string& skeleton,const string& baseHash) {
        auto sessionFile=mail/"session.json";
        require(fs::exists(sessionFile),"Reload your save with MazzleLib, Audio2Face and this project enabled.");
        auto sid=Json::parse(read(sessionFile)).at("session");
        require(sid.is_string() && sid!="","Facial authoring is offline. Reload the game session.");
        Path wem=path(line.at("wem"));
        require(line.at("stamp")==sha(wem),"Recording changed. Scan the project again.");
        request={{"version",1},{"id",id},{"session",sid},{"module",p.module},{"head",source},{"skeleton",skeleton},{"skeleton_hash",baseHash},
                 {"wem",utf(wem.filename())},{"size",fs::file_size(wem)},{"wem_sha",line.at("stamp")},{"hash",hash}};
        uint64_t deadline=GetTickCount64()+10000,beat=0;
        Json progress;
        while (GetTickCount64()<deadline) {
            s.check();
            auto now=GetTickCount64();
            if (now>=beat) {
                require(Json::parse(read(sessionFile)).at("session")==sid,"BG3 session changed. Retry the bake.");
                beat=now+1000;
                request["heartbeat"]=now;
                write(mail/"request.json",request.dump());
            }
            auto r=result();
            if (r.is_object() && r.value("id","")==id) {
                string state=r.at("state");
                if (state=="ready") {
                    active=false;
                    require(r.at("model")==hash && r.at("skeleton_hash")==baseHash && r.at("parts").get<int>()>=1 &&
                            r.at("parts").get<int>()<=1501,"Wrong head or invalid frame count.");
                    return r;
                }
                require(state=="queued"||state=="capturing"||state=="inference"||state=="mixing",
                        r["detail"].is_string()?r["detail"].get<string>():state);
                active=true;
                Json marker={state,r["parts"],r["frames"]};
                if (progress!=marker) {
                    progress=marker;
                    deadline=now+190000;
                }
            }
            Sleep(150);
        }
        throw std::runtime_error("No completed bake from BG3. Check the loaded project and authoring session.");
    }

    using Q=std::array<double,4>;
    static Q unit(Q q) {
        double d=sqrt(q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3]);
        require(std::abs(d-1)<.001,"Invalid bone rotation.");
        for (double& x:q) x/=d;
        return q;
    }
    static Q mul(Q a,Q b) {
        auto [x,y,z,w]=a;
        auto [i,j,k,l]=b;
        return {w*i+x*l+y*k-z*j,w*j-x*k+y*l+z*i,w*k+x*j-y*i+z*l,w*l-x*i-y*j-z*k};
    }
    Json compose(const Json& rig,const Json& meta) {
        std::map<string,Json> bones;
        for (auto& b:rig) bones[b.at("name").get<string>()]=b;
        Json names,times=Json::array(),tracks=Json::object();
        for (int i=1;i<=meta.at("parts").get<int>();i++) {
            s.check();
            auto part=Json::parse(read(mail/(id+"-"+std::to_string(i)+".json")));
            require(part.at("part")==i && part.at("id")==id,"Unexpected bake data.");
            if (names.is_null()) {
                names=part.at("bones");
                auto unique=names.get<std::set<string>>();
                require(unique.contains("jaw") && unique.size()==names.size(),"Invalid facial track set.");
            }
            require(names==part.at("bones"),"Facial tracks changed during capture.");
            for (auto& row:part.at("rows")) {
                auto r=row.get<std::vector<double>>();
                require(r.size()==1+7*names.size() &&
                        std::all_of(r.begin(),r.end(),[](double x){return std::isfinite(x);}),"Malformed facial pose.");
                double t=r[0]/1000;
                require(times.empty()?t==0:t>times.back().get<double>(),"Invalid pose timestamp.");
                times.push_back(t);
                for (size_t j=0;j<names.size();j++) {
                    string name=names.at(j);
                    const double* a=r.data()+1+7*j;
                    Q q=unit({a[3],a[4],a[5],a[6]});
                    if (!bones.contains(name)) {
                        require(std::hypot(a[0],a[1],a[2])<=1e-7 && std::hypot(q[0],q[1],q[2])<=1e-6,
                                "Missing moving bone "+name);
                        continue;
                    }
                    auto& b=bones.at(name);
                    Q rest=unit(b.at("q").get<Q>());
                    Q local=mul(mul(rest,{a[0],a[1],a[2],0}),{-rest[0],-rest[1],-rest[2],rest[3]});
                    auto& tr=tracks[name];
                    for (int k=0;k<3;k++) tr["t"].push_back(b.at("t").at(k).get<double>()+local[k]);
                    auto rot=unit(mul(rest,q));
                    auto& out=tr["q"];
                    double dot=0;
                    if (!out.empty()) for (int k=0;k<4;k++) dot+=out.at(out.size()-4+k).get<double>()*rot[k];
                    for (double x:rot) out.push_back(dot<0?-x:x);
                }
            }
        }
        require(times.size()>=2 && times.size()==meta.at("frames") && tracks.contains("jaw"),"Incomplete facial performance.");
        double end=meta.at("duration").get<double>()/1000;
        double tail=end-times.back().get<double>();
        require(tail>=0 && tail<=.034,"Invalid final pose duration.");
        if (float(end)>float(times.back().get<double>())) {
            times.push_back(end);
            for (auto& tr:tracks) for (string key:{"q","t"}) {
                int n=key=="q"?4:3;
                auto& out=tr[key];
                for (int i=0;i<n;i++) out.push_back(out.at(out.size()-n).get<double>());
            }
        }
        return {{"times",std::move(times)},{"tracks",std::move(tracks)}};
    }
};
