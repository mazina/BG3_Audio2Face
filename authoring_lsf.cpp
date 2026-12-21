#include "authoring_lsf.h"
#include "vendor/lz4/lz4.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <sstream>
#include <unordered_map>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib,"crypt32.lib")

namespace FacialBake {
namespace {
using Xml=pugi::xml_node;
using View=std::string_view;
using U=uint32_t;
using H=uint16_t;
using Q=uint64_t;
constexpr const char* types[]={
    "", "uint8","int16","uint16","int32","uint32","float","double",
    "ivec2","ivec3","ivec4","fvec2","fvec3","fvec4","mat2x2","mat3x3","mat3x4","mat4x3","mat4x4",
    "bool","string","path","FixedString","LSString","uint64","ScratchBuffer","old_int64","int8",
    "TranslatedString","WString","LSWString","guid","int64","TranslatedFSString"
};
void require(bool ok,const string& msg="Malformed LSF resource") {
    if(!ok) throw std::runtime_error(msg);
}
struct Reader {
    View buf;
    View bytes(size_t n) {
        require(n<=buf.size());
        auto v=buf.substr(0,n);
        buf.remove_prefix(n);
        return v;
    }
    template<class T> T get(){
        T v;
        memcpy(&v,bytes(sizeof(T)).data(),sizeof(T));
        return v;
    }
    U word(){return get<U>();}
    string zero(size_t n){
        auto data=bytes(n);
        require(n && data.find('\0')==n-1);
        return string(data.substr(0,n-1));
    }
};
template<class T> void put(string& out,T x){out.append(reinterpret_cast<const char*>(&x),sizeof(x));}
template<class T> T number(View s){
    T n{};
    auto end=s.data()+s.size();
    auto r=std::from_chars(s.data(),end,n);
    require(r.ec==std::errc{} && r.ptr==end && !s.empty(),"Bad LSX number: "+string(s));
    return n;
}
template<class T> string text(T n){
    char b[80];
    auto r=std::to_chars(b,b+sizeof b,n);
    require(r.ec==std::errc{});
    return string(b,r.ptr);
}
string swapGuid(string s,bool swap){
    require(s.size()==16);
    std::reverse(s.begin(),s.begin()+4);
    for(int i=4;i<(swap?16:8);i+=2) std::swap(s[i],s[i+1]);
    return s;
}
int count(U t){
    constexpr int size[]={2,3,4,2,3,4,4,9,12,12,16};
    require(t>=8 && t<=18);
    return size[t-8];
}
U type(Xml a){
    View t=a.attribute("type").value();
    for(U i=1;i<std::size(types);i++) if(t==types[i]) return i;
    throw std::runtime_error("Unknown LSX type "+string(t));
}
string encode(Xml a,U t,bool swap){
    string out,v=a.attribute("value").value();
    switch(t){
    case 1: put(out,number<uint8_t>(v));break;
    case 2: put(out,number<int16_t>(v));break;
    case 3: put(out,number<H>(v));break;
    case 4: put(out,number<int32_t>(v));break;
    case 5: put(out,number<U>(v));break;
    case 6: put(out,number<float>(v));break;
    case 7: put(out,number<double>(v));break;
    case 19:
        if(v=="True")v="true";
        if(v=="False")v="false";
        require(v=="true" || v=="false" || v=="0" || v=="1","Bad LSX boolean");
        out.push_back(v=="1" || v=="true");break;
    case 20:case 21:case 22:case 23:case 29:case 30:return v+'\0';
    case 24:put(out,number<Q>(v));break;
    case 25:{
        if(v.empty()) break;
        DWORD n=0;
        require(CryptStringToBinaryA(v.c_str(),0,CRYPT_STRING_BASE64,nullptr,&n,nullptr,nullptr));
        out.resize(n);
        require(CryptStringToBinaryA(v.c_str(),0,CRYPT_STRING_BASE64,(BYTE*)out.data(),&n,nullptr,nullptr));
        break;
    }
    case 26:case 32:put(out,number<int64_t>(v));break;
    case 27:put(out,number<int8_t>(v));break;
    case 28:{
        auto h=string(a.attribute("handle").value());
        put(out,H(a.attribute("version").as_uint()));
        put(out,U(h.size()+1));return out+h+'\0';
    }
    case 31:{
        std::erase(v,'-');require(v.size()==32,"Invalid LSX guid");
        for(int i=0;i<32;i+=2){
            uint8_t byte;
            auto r=std::from_chars(v.data()+i,v.data()+i+2,byte,16);
            require(r.ec==std::errc{} && r.ptr==v.data()+i+2);
            put(out,byte);
        }
        return swapGuid(out,swap);
    }
    default:{
        require(t>=8 && t<=18,"Unsupported LSX type "+string(types[t]));
        if(v.empty() && t<=13){
            for(int i=0;i<count(t);i++)v+=string(a.first_child().attribute(string(1,"xyzw"[i]).c_str()).value())+" ";
        }
        std::istringstream stream(v);
        string item;
        for(int i=0;i<count(t);i++){
            require(bool(stream>>item),"Short LSX vector");
            if(t<=10) put(out,number<int32_t>(item));
            else put(out,number<float>(item));
        }
        require(!(stream>>item),"Long LSX vector");
    }}
    return out;
}
string decode(Xml a,U t,Reader& r){
    switch(t){
    case 1:return text(r.get<uint8_t>());
    case 2:return text(r.get<int16_t>());
    case 3:return text(r.get<H>());
    case 4:return text(r.get<int32_t>());
    case 5:return text(r.word());
    case 6:return text(r.get<float>());
    case 7:return text(r.get<double>());
    case 19:return r.get<uint8_t>()?"true":"false";
    case 20:case 21:case 22:case 23:case 29:case 30:return r.zero(r.buf.size());
    case 24:return text(r.get<Q>());
    case 25:{
        auto b=r.bytes(r.buf.size());
        if(b.empty())return "";
        DWORD n=0;
        auto flags=CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
        require(CryptBinaryToStringA((BYTE*)b.data(),DWORD(b.size()),flags,nullptr,&n));
        string out(n,0);
        require(CryptBinaryToStringA((BYTE*)b.data(),DWORD(b.size()),flags,out.data(),&n));
        out.resize(n);
        return out;
    }
    case 26:case 32:return text(r.get<int64_t>());
    case 27:return text(r.get<int8_t>());
    case 28:{
        a.append_attribute("version")=r.get<H>();
        a.append_attribute("handle")=r.zero(r.word()).c_str();
        return "";
    }
    case 31:{
        auto b=swapGuid(string(r.bytes(16)),true);
        string out;
        constexpr auto hex="0123456789abcdef";
        for(int i=0;i<16;i++){
            if(i==4 || i==6 || i==8 || i==10)out+='-';
            out+=hex[uint8_t(b[i])>>4];
            out+=hex[b[i]&15];
        }
        return out;
    }
    default:{
        string out;
        for(int i=0;i<count(t);i++){
            if(i)out+=' ';
            out+=t<=10?text(r.get<int32_t>()):text(r.get<float>());
        }
        return out;
    }}
}
enum Section { Names,Keys,Nodes,Attrs,Values };
struct Writer {
    string data[5];
    std::vector<string> buckets[512];
    U nodes=0,attrs=0,format=0;
    bool swap=true;
    U name(string s){
        require(!s.empty() && s.size()<65536,"Invalid LSX name");
        U hash=0;
        for(unsigned char c:s)hash=hash*31+c;
        U i=hash%512;
        auto& b=buckets[i];
        auto n=std::find(b.begin(),b.end(),s)-b.begin();
        if(n==b.size())b.push_back(s);
        require(b.size()<65536);
        return (i<<16)|U(n);
    }
    void node(Xml n,int parent,int& prev,U depth){
        require(n && depth<128,"Invalid or excessively nested LSX");
        auto id=nodes++;
        auto& tree=data[Nodes];
        put(tree,name(n.attribute("id").value()));
        int first=n.child("attribute")?int(attrs):-1;
        if(format==1){
            if(prev!=-1)memcpy(tree.data()+16ull*prev+8,&id,4);
            prev=id;
            put(tree,parent);put(tree,-1);put(tree,first);
            if(auto key=n.attribute("key")){
                put(data[Keys],id);
                put(data[Keys],name(key.value()));
            }
        }else{
            require(!n.attribute("key"),"Node keys require lsf_keys_adjacency");
            put(tree,first);put(tree,parent);
        }
        auto& fields=data[Attrs];
        auto& values=data[Values];
        for(auto a:n.children("attribute")){
            auto t=type(a);
            auto bytes=encode(a,t,swap);
            require(bytes.size()<(1ull<<26) && values.size()+bytes.size()<=UINT32_MAX);
            put(fields,name(a.attribute("id").value()));
            put(fields,U(bytes.size()<<6)|t);
            attrs++;
            if(format==1){
                put(fields,a.next_sibling("attribute")?int(attrs):-1);
                put(fields,U(values.size()));
            }else put(fields,id);
            values+=bytes;
        }
        int last=-1;
        for(auto sub:n.child("children").children("node"))node(sub,id,last,depth+1);
    }
    string build(const pugi::xml_document& doc){
        auto save=doc.child("save"),v=save.child("version");
        string meta=v.attribute("lslib_meta").value();
        swap=meta.empty() || meta.find("bswap_guids")!=string::npos;
        format=meta.find("lsf_keys_adjacency")!=string::npos?1:meta.find("lsf_adjacency")!=string::npos?2:0;
        int prev=-1;
        for(auto region:save.children("region")){
            auto root=region.child("node");
            require(!root.next_sibling("node"),"Multiple region roots");
            node(root,-1,prev,0);
        }
        require(nodes>0,"No LSX regions");
        auto& names=data[Names];
        put(names,U(512));
        for(auto& group:buckets){
            put(names,H(group.size()));
            for(auto& s:group){put(names,H(s.size()));names+=s;}
        }
        string out="LSOF";
        put(out,U(7));
        put(out,(Q(v.attribute("major").as_uint(4))<<55)|(Q(v.attribute("minor").as_uint())<<47)
            |(Q(v.attribute("revision").as_uint())<<31)|v.attribute("build").as_uint());
        for(auto& section:data){put(out,U(section.size()));put(out,U(0));}
        put(out,U(0));put(out,format);
        for(auto k:{Names,Nodes,Attrs,Values,Keys})out+=data[k];
        return out;
    }
};
// Names use a raw LZ4 block. Other compressed sections use LZ4 frames.
string unpack(View raw,U size,bool framed){
    string out(size,0);
    if(!framed){
        require(LZ4_decompress_safe(raw.data(),out.data(),int(raw.size()),int(size))==int(size));
        return out;
    }
    Reader in{raw};
    require(in.word()==0x184d2204,"Expected an LZ4 frame");
    auto flags=in.get<uint8_t>();
    require((flags&0xc1)==0x40);
    in.bytes(1);
    if(flags&8)require(in.get<Q>()==size);
    in.bytes(1);
    U pos=0;
    while(auto n=in.word()){
        auto block=in.bytes(n&0x7fffffff);
        if(n&0x80000000){
            require(block.size()<=size-pos);
            memcpy(out.data()+pos,block.data(),block.size());
            pos+=U(block.size());
        }else{
            auto dict=(flags&32)?0:std::min(int(pos),65536);
            auto p=out.data()+pos;
            int count=LZ4_decompress_safe_usingDict(block.data(),p,int(n),int(size-pos),p-dict,dict);
            require(count>0);
            pos+=count;
        }
        if(flags&16)in.bytes(4);
    }
    if(flags&4)in.bytes(4);
    require(pos==size && in.buf.empty());
    return out;
}
bool equal(Xml a,Xml b,unsigned depth=0){
    require(depth<260,"Excessive LSX nesting");
    View tag=a.name();
    // LSF stores each region under the name of its root node.
    bool root=tag=="region";
    if(tag!=b.name() || (!root && View(a.attribute("id").value())!=b.attribute("id").value()) ||
        View(a.attribute("key").value())!=b.attribute("key").value())return false;
    if(tag=="attribute"){
        U t=type(a);
        if(type(b)!=t)return false;
        if(t==6 || t==7){
            double x=number<double>(a.attribute("value").value()),y=number<double>(b.attribute("value").value());
            if(!std::isfinite(x) || !std::isfinite(y))return x==y || (std::isnan(x) && std::isnan(y));
            return std::abs(x-y)<=std::max(1e-7,2e-7*std::max(std::abs(x),std::abs(y)));
        }
        return encode(a,t,true)==encode(b,t,true);
    }
    auto children=[&](Xml x){
        std::vector<Xml> nodes;
        for(auto c:x.children())if(c.type()==pugi::node_element && (tag!="save" || View(c.name())=="region"))nodes.push_back(c);
        if(tag=="node")std::stable_partition(nodes.begin(),nodes.end(),[](Xml n){return View(n.name())=="attribute";});
        if(tag=="children")std::stable_sort(nodes.begin(),nodes.end(),[](Xml l,Xml r){
            return View(l.attribute("id").value())<r.attribute("id").value();
        });
        return nodes;
    };
    auto left=children(a),right=children(b);
    if(left.size()!=right.size())return false;
    for(size_t i=0;i<left.size();i++)if(!equal(left[i],right[i],depth+1))return false;
    return true;
}
}

bool sameResources(const pugi::xml_document& a,const pugi::xml_document& b){
    return a.child("save") && b.child("save") && equal(a.child("save"),b.child("save"));
}
void loadLsf(const string& bytes,pugi::xml_document& doc){
    Reader r{bytes};
    require(r.bytes(4)=="LSOF","Invalid LSF header");
    U version=r.word();
    require(version>=4 && version<=7,"Unsupported LSF version");
    Q engine=version>=5?r.get<Q>():r.word();
    if(version==4)engine=((engine>>28)<<55)|(((engine>>24)&15)<<47)|(((engine>>16)&255)<<31)|(engine&65535);
    U size[5]{},disk[5]{};
    Q total=0;
    for(U i=0;i<5;i++){
        if(i==Keys && version<6)continue;
        size[i]=r.word();disk[i]=r.word();
        total+=size[i];
        require(total<=512ull*1024*1024 && disk[i]<INT_MAX,"LSF sections too large");
    }
    auto codec=r.word()&15,format=r.word();
    require(format<=2 && (codec==0 || codec==2),"Unsupported LSF metadata or compression");
    string buffers[5];
    Reader sections[5];
    for(auto k:{Names,Nodes,Attrs,Values,Keys}){
        if(!disk[k] || !codec)sections[k].buf=r.bytes(size[k]);
        else{
            buffers[k]=unpack(r.bytes(disk[k]),size[k],k!=Names);
            sections[k].buf=buffers[k];
        }
    }
    require(r.buf.empty());
    auto& names=sections[Names];
    auto groups=names.word();
    require(groups<=65536);
    std::vector<std::vector<string>> strings(groups);
    for(auto& group:strings){
        U n=names.get<H>();
        while(n--)group.emplace_back(names.bytes(names.get<H>()));
    }
    auto lookup=[&](U name){return strings.at(name>>16).at(name&65535).c_str();};
    doc.reset();
    auto save=doc.append_child("save");
    auto v=save.append_child("version");
    v.append_attribute("major")=U(engine>>55)&127;
    v.append_attribute("minor")=U(engine>>47)&255;
    v.append_attribute("revision")=U(engine>>31)&65535;
    v.append_attribute("build")=U(engine)&0x7fffffff;
    v.append_attribute("lslib_meta")=format==1?"v1,bswap_guids,lsf_keys_adjacency":format==2?"v1,bswap_guids,lsf_adjacency":"v1,bswap_guids";
    auto& nodes=sections[Nodes];
    auto& attrs=sections[Attrs];
    auto& keys=sections[Keys];
    auto values=sections[Values].buf;
    std::vector<Xml> tree;
    std::vector<unsigned> depth;
    std::vector<int> owners(attrs.buf.size()/(format==1?16:12),-1);
    while(!nodes.buf.empty()){
        auto id=lookup(nodes.word());
        int parent,first;
        if(format==1){
            parent=nodes.get<int>();nodes.word();first=nodes.get<int>();
        }else{
            first=nodes.get<int>();parent=nodes.get<int>();
        }
        Xml container;
        unsigned level=0;
        if(parent==-1){
            container=save.append_child("region");
            container.append_attribute("id")=id;
        }else{
            auto p=tree.at(parent);
            level=depth.at(parent)+1;
            require(level<128);
            container=p.child("children");
            if(!container)container=p.append_child("children");
        }
        auto node=container.append_child("node");
        node.append_attribute("id")=id;
        if(first!=-1)owners.at(first)=int(tree.size());
        depth.push_back(level);
        tree.push_back(node);
    }
    U offset=0;
    for(U i=0;i<owners.size();i++){
        auto name=lookup(attrs.word());
        auto packed=attrs.word(),t=packed&63,len=packed>>6;
        require(t>0 && t<std::size(types));
        int owner=attrs.get<int>();
        if(format==1){
            if(owner!=-1){
                require(owner>int(i));
                owners.at(owner)=owners[i];
            }
            owner=owners[i];
            offset=attrs.word();
        }
        auto node=tree.at(owner);
        auto children=node.child("children");
        auto a=children?node.insert_child_before("attribute",children):node.append_child("attribute");
        a.append_attribute("id")=name;
        a.append_attribute("type")=types[t];
        require(offset<=values.size() && len<=values.size()-offset);
        Reader input{values.substr(offset,len)};
        auto value=decode(a,t,input);
        require(input.buf.empty());
        if(t!=28)a.append_attribute("value")=value.c_str();
        offset+=len;
    }
    while(!keys.buf.empty()){
        auto node=tree.at(keys.word());
        node.append_attribute("key")=lookup(keys.word());
    }
    require(attrs.buf.empty() && !tree.empty());
}
string compileLsf(const pugi::xml_document& doc){
    string bytes=Writer{}.build(doc);
    pugi::xml_document check;
    loadLsf(bytes,check);
    require(sameResources(doc,check),"LSF round-trip mismatch");
    return bytes;
}
}
