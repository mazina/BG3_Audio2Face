// GR2 v7 LittleEndian64 animation layout, compatible with Norbyte/LSLib.
#include "authoring_gr2.h"
namespace FacialBake {
namespace {
using U=uint32_t;
using Floats=std::vector<float>;
void require(bool ok, const string& msg="GR2 does not match pose history") {
    if (!ok) throw std::runtime_error(msg);
}
std::span<const uint8_t> view(const string& bytes) {
    return {reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size()};
}
Gr2::Node skeleton(Gr2& g) {
    auto sk=g.array({g.root,g.rootType},"Skeletons");
    require(sk.size()==1,"Expected one skeleton");
    return sk.front();
}
Json bones(Gr2& g,bool rigid) {
    auto sk=skeleton(g);
    // Armature names vary on custom Base files. Validate the actual root bone.
    Json out=Json::array();
    for(auto n:g.array(sk,"Bones")) {
        auto name=g.str(n,"Name");
        int parent=g.read<int>(n.p+g.field(n.t,"ParentIndex").offset);
        require(parent>=-1 && parent<int(out.size()),"Invalid bone hierarchy");
        if (rigid && parent==-1) require(out.empty() && name=="Dummy_Root","Expected humanoid Dummy_Root bone");
        Json bone={{"name",name},{"parent",parent}};
        if(rigid) {
            size_t t=n.p+g.field(n.t,"Transform").offset;
            for(int i=0;i<9;++i) require(std::abs(g.read<float>(t+32+i*4)-float(i%4==0))<=1e-4,"Non-rigid bone "+name);
            bone["t"]=g.read<std::array<float,3>>(t+4);
            bone["q"]=g.read<std::array<float,4>>(t+16);
        } else bone["inv"]=g.read<std::array<float,16>>(n.p+g.field(n.t,"InverseWorldTransform").offset);
        out.push_back(std::move(bone));
    }
    return out;
}
struct Section {
    string bytes;
    std::vector<std::array<U,3>> refs;
    U grow(size_t n) {
        auto at=bytes.size();
        require(at+n<=256*1024*1024,"GR2 section too large");
        bytes.resize(at+n);
        return U(at);
    }
    void ref(U at,U target,U section=0) { refs.push_back({at,section,target}); }
    template<class T> void put(U at,T v) {
        require(at+sizeof(T)<=bytes.size(),"GR2 layout error");
        memcpy(bytes.data()+at,&v,sizeof(T));
    }
    void array(U at,const Floats& f) {
        U base=grow(f.size()*4);
        put(at,U(f.size()));
        ref(at+4,base);
        memcpy(bytes.data()+base,f.data(),f.size()*4);
    }
};
struct Writer {
    std::array<Section,5> sections;
    Section& main=sections[0];
    Section& tracks=sections[1];
    Section& types=sections[4];
    std::vector<std::array<U,4>> mixed;
    std::map<string,U> pool;
    U intern(const string& s) {
        require(!s.empty() && s.find('\0')==string::npos,"Invalid animation name");
        auto [it,added]=pool.emplace(s,U(main.bytes.size()));
        if(added) main.bytes.append(s.c_str(),s.size()+1);
        return it->second;
    }
    void field(U at,U kind,const char* name,int type=-1,U count=0) {
        types.put(at,kind);
        types.ref(at+4,intern(name));
        if(type>=0) types.ref(at+12,type,4);
        types.put(at+20,count);
    }
    // Serialized type descriptors use 44-byte records with a zero terminator.
    void schema() {
        types.grow(9064);
        field(0,2,"ArtToolInfo",616,0);
        field(44,2,"ExporterInfo",1100,0);
        field(88,8,"FromFileName");
        field(132,4,"Textures",1408,0);
        field(176,4,"Materials",2332,0);
        field(220,4,"Skeletons",2684,0);
        field(264,4,"VertexDatas",3212,0);
        field(308,4,"TriTopologies",3784,0);
        field(352,4,"Meshes",4796,0);
        field(396,4,"Models",5632,0);
        field(440,4,"TrackGroups",5984,0);
        field(484,4,"Animations",7788,0);
        field(528,5,"ExtendedData");

        field(616,8,"FromArtToolName");
        field(660,19,"ArtToolMajorRevision");
        field(704,19,"ArtToolMinorRevision");
        field(748,19,"ArtToolPointerSize");
        field(792,10,"UnitsPerMeter");
        field(836,10,"Origin",-1,3);
        field(880,10,"RightVector",-1,3);
        field(924,10,"UpVector",-1,3);
        field(968,10,"BackVector",-1,3);
        field(1012,5,"ExtendedData");

        field(1100,8,"ExporterName");
        field(1144,19,"ExporterMajorRevision");
        field(1188,19,"ExporterMinorRevision");
        field(1232,19,"ExporterCustomization");
        field(1276,19,"ExporterBuildNumber");
        field(1320,5,"ExtendedData");

        field(1408,8,"FromFileName");
        field(1452,19,"TextureType");
        field(1496,19,"Width");
        field(1540,19,"Height");
        field(1584,19,"Encoding");
        field(1628,19,"SubFormat");
        field(1672,1,"Layout",1848,0);
        field(1716,3,"Images",2024,0);
        field(1760,5,"ExtendedData");

        field(1848,19,"BytesPerPixel");
        field(1892,19,"ShiftForComponent",-1,4);
        field(1936,19,"BitsForComponent",-1,4);

        field(2024,3,"MIPLevels",2112,0);

        field(2112,19,"Stride");
        field(2156,3,"PixelBytes",2244,0);

        field(2244,12,"UInt8");

        field(2332,8,"Name");
        field(2376,3,"Maps",2552,0);
        field(2420,2,"Texture",1408,0);
        field(2464,5,"ExtendedData");

        field(2552,8,"Usage");
        field(2596,2,"Map",2332,0);

        field(2684,8,"Name");
        field(2728,3,"Bones",2904,0);
        field(2772,19,"LODType");
        field(2816,5,"ExtendedData");

        field(2904,8,"Name");
        field(2948,19,"ParentIndex");
        field(2992,9,"Transform");
        field(3036,10,"InverseWorldTransform",-1,16);
        field(3080,10,"LODError");
        field(3124,5,"ExtendedData");

        field(3212,7,"Vertices");
        field(3256,3,"VertexComponentNames",3388,0);
        field(3300,3,"VertexAnnotationSets",3476,0);

        field(3388,8,"String");

        field(3476,8,"Name");
        field(3520,7,"VertexAnnotations");
        field(3564,19,"IndicesMapFromVertexToAnnotation");
        field(3608,3,"VertexAnnotationIndices",3696,0);

        field(3696,19,"Int32");

        field(3784,3,"Groups",4312,0);
        field(3828,3,"Indices",3696,0);
        field(3872,3,"Indices16",4488,0);
        field(3916,3,"VertexToVertexMap",3696,0);
        field(3960,3,"VertexToTriangleMap",3696,0);
        field(4004,3,"SideToNeighborMap",3696,0);
        field(4048,3,"PolygonIndexStarts",3696,0);
        field(4092,3,"PolygonIndices",3696,0);
        field(4136,3,"BonesForTriangle",3696,0);
        field(4180,3,"TriangleToBoneIndices",3696,0);
        field(4224,3,"TriAnnotationSets",4576,0);

        field(4312,19,"MaterialIndex");
        field(4356,19,"TriFirst");
        field(4400,19,"TriCount");

        field(4488,15,"Int16");

        field(4576,8,"Name");
        field(4620,7,"TriAnnotations");
        field(4664,19,"IndicesMapFromTriToAnnotation");
        field(4708,3,"TriAnnotationIndices",3696,0);

        field(4796,8,"Name");
        field(4840,2,"PrimaryVertexData",3212,0);
        field(4884,3,"MorphTargets",5148,0);
        field(4928,2,"PrimaryTopology",3784,0);
        field(4972,3,"MaterialBindings",5324,0);
        field(5016,3,"BoneBindings",5412,0);
        field(5060,5,"ExtendedData");

        field(5148,8,"ScalarName");
        field(5192,2,"VertexData",3212,0);
        field(5236,19,"DataIsDeltas");

        field(5324,2,"Material",2332,0);

        field(5412,8,"BoneName");
        field(5456,10,"OBBMin",-1,3);
        field(5500,10,"OBBMax",-1,3);
        field(5544,3,"TriangleIndices",3696,0);

        field(5632,8,"Name");
        field(5676,2,"Skeleton",2684,0);
        field(5720,9,"InitialPlacement");
        field(5764,3,"MeshBindings",5896,0);
        field(5808,5,"ExtendedData");

        field(5896,2,"Mesh",4796,0);

        field(5984,8,"Name");
        field(6028,3,"VectorTracks",6468,0);
        field(6072,3,"TransformTracks",6864,0);
        field(6116,3,"TransformLODErrors",7128,0);
        field(6160,3,"TextTracks",7216,0);
        field(6204,9,"InitialPlacement");
        field(6248,19,"AccumulationFlags");
        field(6292,10,"LoopTranslation",-1,3);
        field(6336,2,"PeriodicLoop",7480,0);
        field(6380,5,"ExtendedData");

        field(6468,8,"Name");
        field(6512,20,"TrackKey");
        field(6556,19,"Dimension");
        field(6600,1,"ValueCurve",6688,0);

        field(6688,5,"CurveData");

        field(6776,10,"Real32");

        field(6864,8,"Name");
        field(6908,19,"Flags");
        field(6952,1,"OrientationCurve",6688,0);
        field(6996,1,"PositionCurve",6688,0);
        field(7040,1,"ScaleShearCurve",6688,0);

        field(7128,10,"Real32");

        field(7216,8,"Name");
        field(7260,3,"Entries",7348,0);

        field(7348,10,"TimeStamp");
        field(7392,8,"Text");

        field(7480,10,"Radius");
        field(7524,10,"dAngle");
        field(7568,10,"dZ");
        field(7612,10,"BasisX",-1,3);
        field(7656,10,"BasisY",-1,3);
        field(7700,10,"Axis",-1,3);

        field(7788,8,"Name");
        field(7832,10,"Duration");
        field(7876,10,"TimeStep");
        field(7920,10,"Oversampling");
        field(7964,4,"TrackGroups",5984,0);
        field(8008,19,"DefaultLoopCount");
        field(8052,19,"Flags");
        field(8096,5,"ExtendedData");


        field(8184,1,"CurveDataHeader_D4Constant32f",8360);
        field(8228,15,"Padding");
        field(8272,10,"Controls",-1,4);
        field(8360,12,"Format");
        field(8404,12,"Degree");
        field(8492,1,"CurveDataHeader_D3Constant32f",8360);
        field(8536,15,"Padding");
        field(8580,10,"Controls",-1,3);
        field(8668,1,"CurveDataHeader_DaConstant32f",8360);
        field(8712,15,"Padding");
        field(8756,3,"Controls",6776);
        field(8844,1,"CurveDataHeader_DaK32fC32f",8360);
        field(8888,15,"Padding");
        field(8932,3,"Knots",6776);
        field(8976,3,"Controls",6776);
    }
    void curve(U at,const Floats& times,const Floats& values,U width) {
        require(values.size()==times.size()*width && std::all_of(values.begin(),values.end(),[](float f){return std::isfinite(f);}),"Invalid transform controls");
        bool fixed=times.size()==1;
        U type=fixed?(width==4?8184:width==3?8492:8668):8844;
        U p=main.grow(fixed?(width==4?20:16):28);
        tracks.ref(at,type,4);
        tracks.ref(at+8,p);
        mixed.push_back({1,p,4,type});
        main.put(p,fixed?(width==4?5:width==3?4:3):257);
        if(!fixed) {
            main.array(p+4,times);
            main.array(p+16,values);
        } else if(width==9) main.array(p+4,values);
        else memcpy(main.bytes.data()+p+4,values.data(),4*width);
    }
    string build(const string& name,const Json& data) {
        auto times=data.at("times").get<Floats>();
        auto& all=data.at("tracks");
        require(!times.empty() && all.is_object() && !all.empty() && all.size()<100000,"Empty or oversized animation");
        float last=-1;
        for(float f:times) { require(std::isfinite(f)&&f>=0&&f>last,"Invalid animation timing"); last=f; }
        bool pose=all.begin().value().contains("s");
        require(pose || times.size()>1,"Incomplete facial animation");
        constexpr U art=148, group=236, animation=400;
        main.grow(472);
        main.ref(0,art);
        main.put(108,1); main.ref(112,456); main.ref(456,group);
        main.put(120,1); main.ref(124,464); main.ref(464,animation);
        main.put(art+16,64); main.put(art+20,1.f);
        main.put(art+36,1.f); main.put(art+52,1.f); main.put(art+68,-1.f);
        tracks.grow(60*all.size());
        main.put(group+20,U(all.size())); main.ref(group+24,0,1);
        for(U i:{28,32,48,64}) main.put(group+56+i,1.f);
        main.put(group+124,2);
        main.put(animation+8,std::max(last,1.f/60)); main.put(animation+12,1.f/60); main.put(animation+16,1.f);
        main.put(animation+20,1); main.ref(animation+24,456);
        main.put(animation+32,1); main.put(animation+36,1);
        U at=0;
        for(auto& [key,t]:all.items()) {
            curve(at+12,times,t.at("q").get<Floats>(),4);
            curve(at+28,times,t.at("t").get<Floats>(),3);
            if(pose) curve(at+44,times,t.at("s").get<Floats>(),9);
            else curve(at+44,{0,last},{1,0,0,0,1,0,0,0,1,1,0,0,0,1,0,0,0,1},9);
            at+=60;
        }
        U end32=U(main.bytes.size());
        main.ref(16,intern(name)); main.ref(animation,intern(name));
        main.ref(group,intern("Dummy_Root"));
        main.ref(art,intern(pose?"Mazzle Pose Exporter":"ML Facial Bake"));
        at=0;
        for(auto& [key,t]:all.items()) {tracks.ref(at,intern(key));at+=60;}
        schema();
        main.grow((4-main.bytes.size()%4)%4);
        Section file;
        file.grow(324);
        file.put(0,std::array<U,4>{0x5e499be5,0x141f636f,0xa9eb131e,0xc4edbe90});
        file.put(16,324); file.put(32,7); file.put(44,72); file.put(48,5); file.put(52,4); file.put(68,2147483705u);
        U h=104;
        for(auto& s:sections) {
            U size=U(s.bytes.size()),boundary=h==104?end32:size;
            file.put(h+4,U(file.bytes.size())); file.put(h+8,size); file.put(h+12,size);
            file.put(h+16,4); file.put(h+20,boundary); file.put(h+24,boundary);
            file.bytes+=s.bytes;
            h+=44;
        }
        h=104;
        for(auto& s:sections) {
            file.put(h+28,U(file.bytes.size())); file.put(h+32,U(s.refs.size()));
            for(auto r:s.refs) file.put(file.grow(12),r);
            h+=44;
        }
        for(h=104;h<324;h+=44) {
            file.put(h+36,U(file.bytes.size()));
            if(h==104) {
                file.put(h+40,U(mixed.size()));
                for(auto m:mixed) file.put(file.grow(16),m);
            }
        }
        file.put(36,U(file.bytes.size()));
        U crc=~0u;
        for(size_t i=104;i<file.bytes.size();++i) {
            crc^=uint8_t(file.bytes[i]);
            for(int bit=0;bit<8;++bit) crc=(crc>>1)^((crc&1)?0xedb88320u:0);
        }
        file.put(40,~crc);
        return std::move(file.bytes);
    }
};
}
Json headRig(const Path& model) {
    Gr2 g(view(read(model)));
    return bones(g,true);
}
Json bindings(const string& bytes) {
    Gr2 g(view(bytes));
    Json out={{"bones",bones(g,false)},{"meshes",Json::object()}};
    for(auto n:g.array({g.root,g.rootType},"Meshes")) {
        auto& names=out["meshes"][g.str(n,"Name")]=Json::array();
        for(auto b:g.array(n,"BoneBindings")) names.push_back(g.str(b,"BoneName"));
    }
    return out;
}
void checkClip(const string& bytes,const Json& data) {
    Gr2 g(view(bytes));
    auto anim=g.array({g.root,g.rootType},"Animations");
    require(anim.size()==1);
    auto groups=g.array(anim.front(),"TrackGroups");
    require(groups.size()==1);
    auto tracks=g.array(groups.front(),"TransformTracks");
    auto& expected=data.at("tracks");
    require(tracks.size()==expected.size());
    auto times=data.at("times").get<Floats>();
    require(!times.empty());
    require(g.read<float>(anim[0].p+g.field(anim[0].t,"Duration").offset)==std::max(times.back(),1.f/60));
    std::set<string> seen;
    for(auto track:tracks) {
        auto name=g.str(track,"Name");
        require(seen.insert(name).second && expected.contains(name));
        auto& t=expected.at(name);
        auto compare=[&](const char* field,const char* key) {
            size_t at=track.p+g.field(track.t,field).offset;
            Gr2::Node n{g.pointer(at+8),g.pointer(at)};
            auto values=[&](const char* f) {
                Floats out;
                auto attr=g.field(n.t,f);
                if(attr.kind==10) {
                    require(attr.width<=9);
                    for(U i=0;i<attr.width;++i) out.push_back(g.read<float>(n.p+attr.offset+4*i));
                } else for(auto v:g.array(n,f)) out.push_back(g.read<float>(v.p));
                return out;
            };
            if(t.contains(key)) {
                require(values("Controls")==t.at(key).get<Floats>());
                if(times.size()>1) require(values("Knots")==times);
            } else {
                require(string(key)=="s" && values("Knots")==Floats{0,times.back()} &&
                    values("Controls")==Floats{1,0,0,0,1,0,0,0,1,1,0,0,0,1,0,0,0,1});
            }
        };
        compare("OrientationCurve","q"); compare("PositionCurve","t"); compare("ScaleShearCurve","s");
    }
}
string makeClip(const string& clip,const Json& data) {
    auto bytes=Writer{}.build(clip,data);
    checkClip(bytes,data);
    return bytes;
}
}
