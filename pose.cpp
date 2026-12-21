#include "authoring_gr2.h"
#include <Eigen/Dense>
#include <regex>
#include <algorithm>

namespace FacialBake {
namespace {
using Matrix=Eigen::Matrix4d;
using Linear=Eigen::Matrix3d;
void valid(bool ok,const string& msg) {
    if(!ok) throw std::runtime_error(msg);
}
void invertible(double det) {
    valid(std::isfinite(det) && std::abs(det)>1e-10,"Singular joint matrix. Restore the bone scale and retry.");
}
Json split(const Matrix& local) {
    Linear a=local.topLeftCorner<3,3>(),r=a;
    for(int i=0;;++i) {
        valid(i<32,"Could not separate rotation and scale");
        invertible(r.determinant());
        Linear next=(r+r.inverse().transpose())*.5;
        double error=(next-r).cwiseAbs().maxCoeff();
        r=next;
        if(error<1e-11) break;
    }
    if(r.determinant()<0) r=-r;
    Eigen::Quaterniond q(r);
    Eigen::Index k;
    q.coeffs().cwiseAbs().maxCoeff(&k);
    if(q.coeffs()[k]<0) q.coeffs()*=-1;
    // Eigen column order serializes the transpose expected by GR2.
    Linear scale=r.transpose()*a;
    return {{"t",{local(0,3),local(1,3),local(2,3)}},{"q",{q.x(),q.y(),q.z(),q.w()}},
            {"s",std::vector<double>(scale.data(),scale.data()+9)}};
}
Json reconstruct(const Json& snapshot,const Json& meta,bool ground) {
    std::map<string,Matrix> world;
    std::map<string,double> contacts;
    auto& models=snapshot.at("models");
    auto& palettes=snapshot.at("palettes");
    valid(models.size()==palettes.size(),"Incomplete snapshot");
    for(size_t i=0;i<models.size();++i) {
        auto& mesh=models.at(i);
        string part=mesh.at("part"),name=mesh.at("name");
        auto& asset=meta.at(part);
        auto& palette=palettes.at(i);
        auto& names=asset.at("meshes").at(name);
        valid(!names.empty()&&names.size()==palette.size(),"Mismatched mesh bindings for "+name);
        std::map<string,Matrix> inv;
        for(auto& b:asset.at("bones")) {
            auto raw=b.at("inv").get<std::array<double,16>>();
            Matrix m=Eigen::Map<Matrix>(raw.data());
            m.row(3)<<0,0,0,1;
            inv.emplace(b.at("name").get<string>(),m);
        }
        for(size_t j=0;j<names.size();++j) {
            string bone=names.at(j);
            Matrix skin=Matrix::Identity();
            auto v=palette.at(j).get<std::array<double,12>>();
            skin.topRows<3>()=Eigen::Map<Eigen::Matrix<double,3,4,Eigen::RowMajor>>(v.data());
            auto& inverse=inv.at(bone);
            invertible(inverse.determinant());
            Matrix bind=inverse.inverse(), current=skin*bind;
            valid(current.allFinite(),"Invalid joint matrix");
            if(ground&&part=="Body"&&(bone=="Toes_L"||bone=="Toes_R"||bone=="Ankle_L"||bone=="Ankle_R"))
                contacts[bone]=current(1,3)-bind(1,3);
            if(world.contains(bone)) valid((world.at(bone)-current).cwiseAbs().maxCoeff()<=1e-4,
                "Mesh poses disagree on "+bone+". Keep the character visible and retry.");
            world[bone]=current;
        }
    }
    Json frame;
    for(string part:{"Body","Face"}) {
        auto& bones=meta.at(part+"Rig").at("bones");
        frame[part]=Json::object();
        for(auto& b:bones) {
            string name=b.at("name");
            int index=b.at("parent");
            if(index<0||!world.contains(name)||frame.at("Body").contains(name)) continue;
            string parent=bones.at(index).at("name");
            Matrix local=world.at(name);
            if(parent!="Dummy_Root") {
                valid(world.contains(parent),"Missing parent "+parent+" for "+name);
                invertible(world.at(parent).determinant());
                local=(world.at(parent).inverse()*local).eval();
            }
            frame[part][name]=split(local);
        }
    }
    for(auto bone:{"Root_M","Head_M","Wrist_L","Wrist_R"})
        valid(frame.at("Body").contains(bone),"Incomplete humanoid body pose");
    if(ground) {
        valid(contacts.size()==4,"Ground feet needs both ankle and toe pairs. Uncheck it for this rig.");
        auto& y=frame.at("Body").at("Root_M").at("t").at(1);
        y=y.get<double>()-std::min_element(contacts.begin(),contacts.end(),[](auto& a,auto& b){return a.second<b.second;})->second;
    }
    return frame;
}
Json tracks(const Json& frames,const string& part) {
    Json data;
    auto& first=frames.at(0).at(part);
    valid(first.is_object()&&!first.empty(),"No tracks for "+part);
    size_t i=0;
    for(auto& f:frames) {
        data["times"].push_back(double(i++)/60);
        auto& frame=f.at(part);
        valid(frame.size()==first.size(),"Bone selection changed. Save a new sequence.");
        for(auto& [name,_]:first.items()) {
            valid(frame.contains(name),"Bone selection changed. Save a new sequence.");
            auto& src=frame.at(name);
            auto& track=data["tracks"][name];
            for(string field:{"q","t","s"}) {
                auto& v=src.at(field);
                auto& out=track[field];
                valid(v.is_array()&&v.size()==(field=="q"?4:field=="t"?3:9),"Invalid transform for "+name);
                double dot=0;
                if(field=="q"&&!out.empty()) for(int j=0;j<4;++j)
                    dot+=out.at(out.size()-4+j).get<double>()*v.at(j).get<double>();
                for(auto& value:v) out.push_back(value.get<double>()*(dot<0?-1:1));
            }
        }
    }
    return data;
}
struct Output {
    Path file;
    string before,bytes;
};
void publish(Session& s,std::vector<Output>& files) {
    Path dir=files.front().file.parent_path()/path(guid());
    valid(fs::create_directory(dir),"Cannot stage pose output");
    size_t done=0;
    auto cleanup=[&]() {
        std::error_code ec;
        for(auto& f:files) {
            fs::remove(dir/f.file.filename(),ec);
            fs::remove(dir/(f.file.filename().wstring()+L".bak"),ec);
        }
        fs::remove(dir,ec);
    };
    try {
        for(auto& f:files) write(dir/f.file.filename(),f.bytes);
        s.check();
        s.report("pose_ready","Finishing pose export…");
        s.confirm("commit");
        s.check();
        s.report("publishing","Saving the verified pose…");
        s.check();
        for(auto& f:files) {
            Path temp=dir/f.file.filename();
            valid(!fs::is_symlink(f.file)&&(!fs::exists(f.file)?string{}:sha(f.file))==f.before,"Output changed during export");
            if(f.before.empty()) {
                fs::copy_file(temp,f.file);
            } else {
                fs::copy_file(f.file,dir/(f.file.filename().wstring()+L".bak"));
                fs::rename(temp,f.file);
            }
            ++done;
        }
    } catch(...) {
        while(done) {
            auto& f=files[--done];
            if(f.before.empty()) fs::remove(f.file);
            else fs::rename(dir/(f.file.filename().wstring()+L".bak"),f.file);
        }
        cleanup();
        throw;
    }
    cleanup();
}
}
void pose(Session& s,const Json& request,const Path& output) {
    string name=request.at("name"),selection=request.at("parts");
    valid(name.size()<=63&&std::regex_match(name,std::regex("[A-Za-z0-9][A-Za-z0-9_-]*"))&&
        !std::regex_match(name,std::regex("CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9]",std::regex::icase)),
        "Use a short file name with letters, digits, underscores or dashes.");
    std::vector<string> parts;
    if(selection=="body"||selection=="both") parts.push_back("Body");
    if(selection=="face"||selection=="both") parts.push_back("Face");
    valid(!parts.empty(),"Unknown pose selection");
    bool append=request.at("append")==true,ground=selection!="face"&&request.value("ground",false);
    fs::create_directories(output);
    std::vector<Output> files;
    for(auto& part:parts) files.push_back({output/(name+"_"+part+".GR2")});
    files.push_back({output/(name+".pose.json")});
    for(auto& f:files) {
        valid(!fs::is_symlink(f.file)&&fs::weakly_canonical(f.file).parent_path()==fs::canonical(output),"Output must be a regular file in Animations");
        if(append) {
            valid(fs::is_regular_file(f.file),"Append requires the original matching pose files and .pose.json.");
            f.before=sha(f.file);
        } else valid(!fs::exists(f.file),"That pose already exists. Choose another name or append a frame.");
    }
    Json history={{"version",1},{"ground",ground},{"parts",parts},{"rigs",request.at("rigs")},{"frames",Json::array()}};
    if(append) {
        Json old=Json::parse(read(files.back().file));
        valid(old.value("ground",false)==ground,"Select the same Ground feet setting used for the first frame.");
        for(auto key:{"version","parts","rigs"}) valid(old.at(key)==history.at(key),"Different skeleton or track selection. Save a new pose.");
        valid(old.at("frames").is_array()&&!old.at("frames").empty(),"Invalid pose history.");
        for(size_t i=0;i<parts.size();++i) {
            s.check();
            valid(old.at("hashes").at(parts[i])==files[i].before,"Existing animation was edited. Save a new pose.");
            checkClip(read(files[i].file),tracks(old.at("frames"),parts[i]));
        }
        history=std::move(old);
    }
    s.report("working","Resolving the captured body and head…");
    Json meta;
    auto& assets=request.at("assets");
    for(string key:{"Body","Face","BodyRig","FaceRig"}) {
        s.check();
        Path file=s.root/(key+".bin");
        if(key=="FaceRig"&&!fs::exists(file)&&assets.at(key)==assets.at("Face")) meta[key]=meta.at("Face");
        else {
            auto bytes=read(file);
            valid(digest(bytes)==assets.at(key).get<string>(),"Incomplete asset transfer");
            meta[key]=bindings(bytes);
        }
    }
    auto local=reconstruct(Json::parse(read(s.root/"pose.json")),meta,ground);
    Json frame;
    for(auto& part:parts) frame[part]=local.at(part);
    history["frames"].push_back(std::move(frame));
    history["hashes"]=Json::object();
    s.report("working","Writing and verifying GR2 tracks…");
    string names;
    for(size_t i=0;i<parts.size();++i) {
        s.check();
        auto& f=files[i];
        f.bytes=makeClip(utf(f.file.stem()),tracks(history.at("frames"),parts[i]));
        history["hashes"][parts[i]]=digest(f.bytes);
        if(i) names+="   ·   ";
        names+=utf(f.file.filename());
    }
    files.back().bytes=history.dump();
    publish(s,files);
    auto n=history.at("frames").size();
    s.report("done","Saved "+std::to_string(n)+(n==1?" frame":" frames")+" in Script Extender / Mazzle_Lib / Animations\n"+names);
}
}
