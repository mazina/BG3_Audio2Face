// GR2 field/relocation layout follows Norbyte/LSLib (MIT). BitKnit: vendor/rans.h.
#include "calibration.h"
#include "vendor/rans.h"
#include <unordered_map>
#include <set>
namespace {
struct Field {uint32_t kind=0,width=0;size_t type=0,offset=0,size=0;std::string name;};
struct Type {std::vector<Field> fields;size_t size=0;};
class Gr2 {
 std::vector<uint8_t> data;std::map<size_t,Type> types;size_t ptrSize=8;
 template<class T>static T get(std::span<uint8_t const>b,size_t p){if(p>b.size()||sizeof(T)>b.size()-p)throw std::runtime_error("GR2 read out of bounds");T v;memcpy(&v,b.data()+p,sizeof(v));return v;}
 std::vector<uint8_t> unpack(std::span<uint8_t const>b,size_t at,size_t len,size_t expanded,uint32_t compression){if(at>b.size()||len>b.size()-at||expanded>256*1024*1024)throw std::runtime_error("GR2 section bounds");std::vector<uint8_t>o(expanded);if(!expanded)return o;if(compression==0){if(len!=expanded)throw std::runtime_error("GR2 raw length");memcpy(o.data(),b.data()+at,len);}else if(compression==4){std::vector<uint16_t> input((len+1)/2);memcpy(input.data(),b.data()+at,len);rans::bitknit2_state decoder(o.data(),o.size());if(!decoder.decode(input.data(),len))throw std::runtime_error("GR2 BitKnit decode failed");}else throw std::runtime_error("Unsupported GR2 compression "+std::to_string(compression));return o;}
public:
 size_t rootType=0,root=0;
 template<class T>T read(size_t p)const{return get<T>(data,p);}
 size_t pointer(size_t p)const{return ptrSize==8?size_t(read<uint64_t>(p)):read<uint32_t>(p);}
 std::string string(size_t p)const{if(!p)return {};if(p>=data.size())throw std::runtime_error("GR2 string bounds");auto end=std::find(data.begin()+p,data.end(),0);if(end==data.end())throw std::runtime_error("GR2 unterminated string");return {data.begin()+p,end};}
 explicit Gr2(std::span<uint8_t const>b){
  static constexpr uint8_t m64[]={0xe5,0x2f,0x4a,0xe1,0x6f,0xc2,0x8a,0xee,0x1e,0xd2,0xb4,0x4c,0x90,0xd7,0x55,0xaf};
  static constexpr uint8_t old64[]={0xe5,0x9b,0x49,0x5e,0x6f,0x63,0x1f,0x14,0x1e,0x13,0xeb,0xa9,0x90,0xbe,0xed,0xc4};
  static constexpr uint8_t m32[]={0x29,0xde,0x6c,0xc0,0xba,0xa4,0x53,0x2b,0x25,0xf5,0xb7,0xa5,0xf6,0x66,0xe2,0xee};
  if(b.size()<104)throw std::runtime_error("Short GR2");if(memcmp(b.data(),m64,16)&&memcmp(b.data(),old64,16)){if(memcmp(b.data(),m32,16))throw std::runtime_error("Unsupported GR2 signature");ptrSize=4;}
  if(get<uint32_t>(b,20)!=0||get<uint32_t>(b,32)!=7)throw std::runtime_error("Unsupported GR2 header");auto count=get<uint32_t>(b,48);if(count>256)throw std::runtime_error("GR2 section count");
  std::vector<std::array<uint32_t,11>> sec(count);std::vector<size_t> base(count);data.resize(8);
  for(size_t i=0;i<count;i++){sec[i]=get<std::array<uint32_t,11>>(b,32+get<uint32_t>(b,44)+44*i);auto&s=sec[i];auto out=unpack(b,s[1],s[2],s[3],s[0]);base[i]=data.size();data.insert(data.end(),out.begin(),out.end());data.resize((data.size()+7)&~size_t(7));if(data.size()>512*1024*1024)throw std::runtime_error("GR2 expanded size");}
  for(size_t i=0;i<count;i++){auto&s=sec[i];if(!s[8])continue;size_t at=s[7],len=size_t(s[8])*12;if(s[0]==4){len=get<uint32_t>(b,at);at+=4;}auto rel=unpack(b,at,len,size_t(s[8])*12,s[0]==4?4:0);
   for(size_t j=0;j<s[8];j++){auto off=get<uint32_t>(rel,j*12),si=get<uint32_t>(rel,j*12+4),so=get<uint32_t>(rel,j*12+8);if(si>=count||off+ptrSize>s[3]||so>=sec[si][3])throw std::runtime_error("GR2 relocation bounds");uint64_t target=base[si]+so;memcpy(data.data()+base[i]+off,&target,ptrSize);}}
  auto resolve=[&](size_t pos){auto si=get<uint32_t>(b,pos),so=get<uint32_t>(b,pos+4);if(si>=count||so>=sec[si][3])throw std::runtime_error("GR2 root bounds");return base[si]+so;};rootType=resolve(52);root=resolve(60);
 }
 Type const& type(size_t at,int depth=0){if(depth>32)throw std::runtime_error("GR2 inline type recursion");auto found=types.find(at);if(found!=types.end())return found->second;if(!at)throw std::runtime_error("GR2 null type");Type t;
  for(size_t i=0;i<256;i++){size_t p=at+i*(20+3*ptrSize);Field f;f.kind=read<uint32_t>(p);if(!f.kind)return types.emplace(at,std::move(t)).first->second;f.name=string(pointer(p+4));f.type=pointer(p+4+ptrSize);f.width=read<uint32_t>(p+4+2*ptrSize);f.offset=t.size;
   switch(f.kind){case 1:f.size=type(f.type,depth+1).size;break;case 2:case 8:f.size=ptrSize;break;case 3:case 4:f.size=4+ptrSize;break;case 5:f.size=2*ptrSize;break;case 7:f.size=4+2*ptrSize;break;case 9:f.size=68;break;case 10:case 19:case 20:f.size=4;break;case 11:case 12:case 13:case 14:f.size=1;break;case 15:case 16:case 17:case 18:case 21:f.size=2;break;default:throw std::runtime_error("GR2 unsupported field");}if(f.width>1048576||f.size>268435456)throw std::runtime_error("Invalid GR2 field width");f.size*=std::max(1u,f.width);t.size+=f.size;t.fields.push_back(f);}
  throw std::runtime_error("GR2 unterminated type");
 }
 Field field(size_t typeAt,std::string const& name){for(auto const&f:type(typeAt).fields)if(f.name==name)return f;std::string seen;for(auto const&f:type(typeAt).fields)seen+=f.name+",";throw std::runtime_error("GR2 missing field "+name+" in "+seen);}
 struct Node {size_t p,t;};
 Node ref(Node n,std::string const& name){auto f=field(n.t,name);return {pointer(n.p+f.offset),f.type};}
 std::string str(Node n,std::string const& name){auto f=field(n.t,name);return string(pointer(n.p+f.offset));}
 std::vector<Node> array(Node n,std::string const& name){auto f=field(n.t,name);size_t p=n.p+f.offset,t=f.type;uint32_t count;size_t a;if(f.kind==7){t=pointer(p);count=read<uint32_t>(p+ptrSize);a=pointer(p+ptrSize+4);}else{count=read<uint32_t>(p);a=pointer(p+4);}if(count>2000000)throw std::runtime_error("GR2 array length");size_t stride=f.kind==4?ptrSize:type(t).size;if(count&&(!stride||!a||a>=data.size()||count>(data.size()-a)/stride))throw std::runtime_error("GR2 array bounds");std::vector<Node>out;out.reserve(count);for(size_t i=0;i<count;i++)out.push_back({f.kind==4?pointer(a+i*stride):a+i*stride,t});return out;}
};
double rounded(float x){return std::nearbyint(double(x)*1000000.)/1000000.;}
}
static Rig ReadSkeleton(Gr2& g){Rig r;Gr2::Node root{g.root,g.rootType};auto sk=g.array(root,"Skeletons");if(sk.size()!=1)throw std::runtime_error("Expected one head skeleton");auto bones=g.array(sk[0],"Bones");
 for(auto n:bones){std::string name=g.str(n,"Name");int parent=g.read<int32_t>(n.p+g.field(n.t,"ParentIndex").offset);if(parent>=int(r.names.size())||parent< -1)throw std::runtime_error("Invalid bone parent order");size_t t=n.p+g.field(n.t,"Transform").offset;auto flags=g.read<uint32_t>(t);Eigen::Matrix4f m=Eigen::Matrix4f::Identity();if(flags&2){Eigen::Quaternionf q(g.read<float>(t+28),g.read<float>(t+16),g.read<float>(t+20),g.read<float>(t+24));m.topLeftCorner<3,3>()=q.normalized().toRotationMatrix();}if(flags&4){Eigen::Matrix3f s;for(int i=0;i<3;i++)for(int j=0;j<3;j++)s(i,j)=g.read<float>(t+32+4*(j*3+i));m.topLeftCorner<3,3>()=(m.topLeftCorner<3,3>()*s).eval();}if(flags&1)for(int i=0;i<3;i++)m(i,3)=g.read<float>(t+4+4*i);Eigen::Matrix4d local=m.cast<double>();for(int i=0;i<16;i++)local.data()[i]=rounded(m.data()[i]);if(name.empty()||!local.allFinite()||!r.index.emplace(name,int(r.names.size())).second)throw std::runtime_error("Invalid or duplicate skeleton bone: "+name);r.names.push_back(name);r.parents.push_back(parent);r.local.push_back(local);r.rest.push_back(parent<0?local:(r.rest[parent]*local).eval());}
 return r;
}
static Rig ReadSkin(Gr2& g,Rig r){
 Gr2::Node root{g.root,g.rootType};
 size_t best=0;
 for(auto n:g.array(root,"Meshes")){Mesh m;m.name=g.str(n,"Name");std::string upper=m.name;std::transform(upper.begin(),upper.end(),upper.begin(),[](unsigned char c){return char(toupper(c));});if(upper.find("_LOD")!=std::string::npos)continue;std::vector<std::string> palette;
  for(auto bind:g.array(n,"BoneBindings"))palette.push_back(g.str(bind,"BoneName"));
  if(palette.empty())continue;auto vd=g.ref(n,"PrimaryVertexData");auto vertices=g.array(vd,"Vertices");if(vertices.empty())continue;bool skinned=false;for(auto const&f:g.type(vertices[0].t).fields)if(f.name=="BoneIndices")skinned=true;if(!skinned)continue;auto pf=g.field(vertices[0].t,"Position"),inf=g.field(vertices[0].t,"BoneIndices"),wf=g.field(vertices[0].t,"BoneWeights");if(pf.kind!=10||pf.width!=3||inf.width!=4||wf.width!=4||wf.kind!=14)throw std::runtime_error("Unsupported GR2 skinned vertex format");
  std::map<std::array<uint8_t,20>,int>unique;std::vector<std::array<uint8_t,20>>values;std::vector<int>remap;
  for(auto v:vertices){std::array<uint8_t,20>key{};for(size_t i=0;i<12;i++)key[i]=g.read<uint8_t>(v.p+pf.offset+i);for(size_t i=0;i<4;i++){key[12+i]=g.read<uint8_t>(v.p+inf.offset+i);key[16+i]=g.read<uint8_t>(v.p+wf.offset+i);}auto[it,inserted]=unique.emplace(key,int(values.size()));if(inserted)values.push_back(key);remap.push_back(it->second);}
  // Mesh indices address its own palette. Resolve only weighted entries by name.
  std::vector<int> indicesByBone(palette.size(),-1);
  for(size_t k=0;k<palette.size();++k){
   auto it=r.index.find(palette[k]);
   if(it!=r.index.end())indicesByBone[k]=it->second;
  }
  m.p.resize(values.size(),3);m.w=Mat::Zero(values.size(),r.names.size());for(size_t i=0;i<values.size();i++){auto&v=values[i];for(int j=0;j<3;j++){float p;memcpy(&p,v.data()+j*4,4);m.p(i,j)=rounded(p);}for(int j=0;j<4;j++)if(v[16+j]){if(v[12+j]>=palette.size())throw std::runtime_error("GR2 bone binding bounds");auto k=v[12+j];
   if(indicesByBone[k]<0)throw std::runtime_error("Weighted bone missing from skeleton: "+palette[k]);
   m.w(i,indicesByBone[k])+=v[16+j]/255.;}}
  auto topo=g.ref(n,"PrimaryTopology");auto indices=g.array(topo,"Indices");bool small=false;if(indices.empty()){indices=g.array(topo,"Indices16");small=true;}if(indices.size()%3)throw std::runtime_error("GR2 triangle count");for(size_t i=0;i<indices.size();i+=3){Eigen::Vector3i tri;for(int j=0;j<3;j++){auto ix=small?g.read<uint16_t>(indices[i+j].p):g.read<uint32_t>(indices[i+j].p);tri[j]=remap.at(ix);}m.tri.push_back(tri);}
  int lips=0;for(size_t j=0;j<r.names.size();j++)if(r.names[j].starts_with("upperlip_")&&m.w.col(j).maxCoeff()>0)lips++;if(lips>=5&&values.size()>best){best=values.size();r.head=r.meshes.size();}r.meshes.push_back(std::move(m));
 }if(!best)throw std::runtime_error("No supported humanoid skin mesh");return r;}
// Single-file inspection for offline export tools. Never used for game calibration.
Rig ReadGr2(std::span<uint8_t const> bytes){
 Gr2 model(bytes);
 return ReadSkin(model,ReadSkeleton(model));
}
Rig ReadRegisteredHead(std::span<uint8_t const> model,std::span<uint8_t const> skeleton){
 Gr2 base(skeleton);
 auto rig=ReadSkeleton(base);
 Gr2 skin(model);
 return ReadSkin(skin,std::move(rig));
}
Json RigJson(Rig const&r){Json j;j["names"]=r.names;j["parents"]=r.parents;j["head"]=r.meshes[r.head].name;for(size_t k=0;k<r.names.size();k++){Json a=Json::array();for(int i=0;i<4;i++){Json row=Json::array();for(int c=0;c<4;c++)row.push_back(r.local[k](i,c));a.push_back(row);}j["local"].push_back(a);}for(auto const&m:r.meshes){Json o;o["name"]=m.name;for(int i=0;i<m.p.rows();i++){o["p"].push_back({m.p(i,0),m.p(i,1),m.p(i,2)});Json w=Json::array();for(int c=0;c<m.w.cols();c++)w.push_back(m.w(i,c));o["w"].push_back(w);}for(auto const&t:m.tri)o["tri"].push_back({t[0],t[1],t[2]});j["meshes"].push_back(o);}return j;}
#include "gr2_writer.inl"
