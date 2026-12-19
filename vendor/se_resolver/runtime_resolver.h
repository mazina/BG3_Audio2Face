#pragma once
#include <array>
#include <span>
#include <limits>
#include "resolver_forms.h"
namespace RuntimeResolver {
struct Section {uint32_t rva,bytes,flags;};
struct Symbol {uint32_t rva,bytes;};
struct Resolution {
 bool scriptBuffer=false;
 std::array<uint32_t,static_cast<size_t>(Id::Count)> rva{};
 std::array<Symbol,static_cast<size_t>(Id::Count)> symbols{};
 std::array<Form const*,static_cast<size_t>(Id::Count)> forms{};
};
static size_t Slot(Id id){return static_cast<size_t>(id);}
struct Image {
 std::span<Byte const> memory;uintptr_t pointerBase=0;std::vector<Section> sections;
 bool Range(uint32_t r,size_t count)const{return r<memory.size() && count<=memory.size()-r;}
 bool InSection(uint32_t r,size_t count,uint32_t need,uint32_t forbid=0)const{
  if(!Range(r,count))return false;
  for(auto const& s:sections)if(r>=s.rva && count<=s.bytes && r-s.rva<=s.bytes-count && (s.flags&need)==need && !(s.flags&forbid))return true;
  return false;
 }
 template<class T>bool Read(uint32_t r,T& value)const{if(!Range(r,sizeof(T)))return false;memcpy(&value,memory.data()+r,sizeof(T));return true;}
 bool Pointer(uint64_t value,uint32_t& out)const{if(value<pointerBase || value-pointerBase>UINT32_MAX)return false;out=static_cast<uint32_t>(value-pointerBase);return Range(out,1);}
 bool Text(uint32_t r,char const* expected)const{size_t n=strlen(expected)+1;return Range(r,n)&&memcmp(memory.data()+r,expected,n)==0;}
 bool SignedTarget(uint32_t instructionEnd,uint32_t displacement,uint32_t& target)const{
  int32_t d{};if(!Read(displacement,d))return false;int64_t t=static_cast<int64_t>(instructionEnd)+d;
  if(t<0 || t>UINT32_MAX)return false;target=static_cast<uint32_t>(t);return Range(target,1);
 }
};
static bool ValidateImage(Image const& image,std::string& why){
 IMAGE_DOS_HEADER dos{};if(!image.Read(0,dos)||dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<0){why="invalid DOS header";return false;}
 IMAGE_NT_HEADERS64 nt{};if(!image.Read(static_cast<uint32_t>(dos.e_lfanew),nt)||nt.Signature!=IMAGE_NT_SIGNATURE||nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC||nt.OptionalHeader.SizeOfImage!=image.memory.size()||nt.FileHeader.SizeOfOptionalHeader!=sizeof(IMAGE_OPTIONAL_HEADER64)||nt.FileHeader.NumberOfSections==0||nt.FileHeader.NumberOfSections>96){why="invalid mapped PE";return false;}
 if(image.sections.size()!=nt.FileHeader.NumberOfSections){why="PE section count mismatch";return false;}
 uint64_t table=static_cast<uint32_t>(dos.e_lfanew)+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+nt.FileHeader.SizeOfOptionalHeader;
 if(table>UINT32_MAX||!image.Range(static_cast<uint32_t>(table),image.sections.size()*sizeof(IMAGE_SECTION_HEADER))){why="PE section table bounds";return false;}
 for(size_t i=0;i<image.sections.size();++i){IMAGE_SECTION_HEADER raw{};image.Read(static_cast<uint32_t>(table+i*sizeof(raw)),raw);auto const& sec=image.sections[i];
  if(sec.rva!=raw.VirtualAddress||sec.bytes!=std::max(raw.Misc.VirtualSize,raw.SizeOfRawData)||sec.flags!=raw.Characteristics||!image.Range(sec.rva,sec.bytes)){why="PE section bounds mismatch";return false;}
  for(size_t j=0;j<i;++j){auto const& prior=image.sections[j];if(sec.rva<prior.rva+prior.bytes&&prior.rva<sec.rva+sec.bytes){why="overlapping PE sections";return false;}}
 }
 return true;
}
static bool Pattern(Image const& image,uint32_t at,Form const& form){
 if(!image.InSection(at,form.bytes,IMAGE_SCN_MEM_EXECUTE)||!image.Range(at,form.patternBytes))return false;
 for(uint32_t i=0;i<form.patternBytes;++i){bool skip=false;for(size_t j=0;j<form.maskCount;++j){auto m=form.masks[j];if(i>=m.offset && i-m.offset<m.bytes){skip=true;break;}}if(!skip && image.memory[at+i]!=form.pattern[i])return false;}
 auto const& witnesses=FormWitnesses[&form-Forms];
 for(size_t j=0;j<witnesses.count;++j){auto w=witnesses.items[j];if(!image.Range(at+w.offset,w.count)||memcmp(image.memory.data()+at+w.offset,w.bytes,w.count))return false;}
 return true;
}
struct Candidate {uint32_t rva;Form const* form;};
static bool Discover(Image const& image,Resolution& result,std::string& why, std::span<Name const> requested=Names){
 std::array<std::vector<Candidate>,static_cast<size_t>(Id::TLSIndex)> candidates;
 // PE unwind entries supply function boundaries. Aligned leaf entries are also
 // considered because x64 leaf routines legitimately have no unwind record.
 auto dos=reinterpret_cast<IMAGE_DOS_HEADER const*>(image.memory.data());auto nt=reinterpret_cast<IMAGE_NT_HEADERS64 const*>(image.memory.data()+dos->e_lfanew);
 auto dir=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
 if(!dir.Size || dir.Size%sizeof(RUNTIME_FUNCTION)||!image.Range(dir.VirtualAddress,dir.Size)){why="invalid PE unwind directory";return false;}
 std::vector<RUNTIME_FUNCTION> functions;uint32_t previous=0;
 for(uint32_t off=0;off<dir.Size;off+=sizeof(RUNTIME_FUNCTION)){RUNTIME_FUNCTION f{};image.Read(dir.VirtualAddress+off,f);
  if(f.BeginAddress>=f.EndAddress || f.BeginAddress<previous || !image.InSection(f.BeginAddress,f.EndAddress-f.BeginAddress,IMAGE_SCN_MEM_EXECUTE)||!image.Range(f.UnwindData,4)){why="invalid PE function boundary";return false;}previous=f.EndAddress;functions.push_back(f);
 }
 // Chained unwind records divide optimized functions into owned ranges.
 // Only explicit PE chain ownership may extend a function boundary.
 auto const rawFunctions=functions;std::vector<uint32_t> owners;
 std::vector<RUNTIME_FUNCTION> joined;
 for(auto const& f:functions){RUNTIME_FUNCTION root=f;unsigned depth=0;
  for(;;){uint8_t flags{},codes{};if(!image.Read(root.UnwindData,flags)||!image.Read(root.UnwindData+2,codes)){why="unwind header bounds";return false;}
   if(!(flags>>3&4))break;
   uint32_t tail=root.UnwindData+4+((static_cast<uint32_t>(codes)+1)&~1u)*2;
   RUNTIME_FUNCTION parent{};if(++depth>32||!image.Read(tail,parent)||parent.BeginAddress>=parent.EndAddress){why="invalid unwind chain";return false;}
   auto found=std::lower_bound(functions.begin(),functions.end(),parent.BeginAddress,[](RUNTIME_FUNCTION const& x,uint32_t r){return x.BeginAddress<r;});
   if(found==functions.end()||memcmp(&*found,&parent,sizeof(parent))){why="unwind chain parent mismatch";return false;}root=parent;
  }
  owners.push_back(root.BeginAddress);
 }
 for(size_t i=0;i<functions.size();++i)if(owners[i]==functions[i].BeginAddress)joined.push_back(functions[i]);
 for(size_t i=0;i<functions.size();++i){auto found=std::lower_bound(joined.begin(),joined.end(),owners[i],[](RUNTIME_FUNCTION const& x,uint32_t r){return x.BeginAddress<r;});
  if(found==joined.end()||found->BeginAddress!=owners[i]){why="missing unwind root";return false;}found->EndAddress=std::max(found->EndAddress,functions[i].EndAddress);
 }
 auto owned=[&](uint32_t root,uint32_t at,uint32_t count){uint64_t end=static_cast<uint64_t>(at)+count;
  auto next=std::upper_bound(rawFunctions.begin(),rawFunctions.end(),at,[](uint32_t r,RUNTIME_FUNCTION const& f){return r<f.BeginAddress;});
  if(next==rawFunctions.begin())return false;--next;
  while(static_cast<uint64_t>(at)<end){size_t i=static_cast<size_t>(next-rawFunctions.begin());if(next==rawFunctions.end()||owners[i]!=root||at<next->BeginAddress||at>=next->EndAddress)return false;
   if(end<=next->EndAddress)return true;at=next->EndAddress;++next;
  }return true;
 };
 functions.swap(joined);
 std::vector<uint32_t> starts;for(auto const& f:functions)starts.push_back(f.BeginAddress);
 for(auto const& section:image.sections)if(section.flags&IMAGE_SCN_MEM_EXECUTE){
  uint32_t at=(section.rva+15)&~15u;
  for(;at-section.rva<section.bytes;at+=16){
   auto next=std::upper_bound(rawFunctions.begin(),rawFunctions.end(),at,[](uint32_t r,RUNTIME_FUNCTION const& f){return r<f.BeginAddress;});
   if(next!=rawFunctions.begin()){auto const& prior=*(next-1);if(at>=prior.BeginAddress&&at<prior.EndAddress)continue;}
   starts.push_back(at);
  }
 }
 std::sort(starts.begin(),starts.end());starts.erase(std::unique(starts.begin(),starts.end()),starts.end());
 for(uint32_t at:starts){auto boundary=std::lower_bound(functions.begin(),functions.end(),at,[](RUNTIME_FUNCTION const& f,uint32_t r){return f.BeginAddress<r;});
  for(auto const& form:Forms){if(!Pattern(image,at,form))continue;bool bounded=boundary!=functions.end()&&boundary->BeginAddress==at;
   if(form.unwind&&!bounded)continue;
   if(bounded){bool valid=owned(at,at,form.patternBytes);auto const& witnesses=FormWitnesses[&form-Forms];
    for(size_t i=0;valid&&i<witnesses.count;++i){auto w=witnesses.items[i];valid=owned(at,at+w.offset,w.count);}
    for(size_t i=0;valid&&i<form.relationCount;++i)valid=owned(at,at+form.relations[i].offset,4);
    if(!valid)continue;
   }
   if(!bounded){auto next=std::lower_bound(rawFunctions.begin(),rawFunctions.end(),at,[](RUNTIME_FUNCTION const& f,uint32_t r){return f.BeginAddress<r;});
    if(next!=rawFunctions.end()&&form.bytes>next->BeginAddress-at)continue;
   }
   candidates[Slot(form.id)].push_back({at,&form});}
 }
 if(candidates[Slot(Id::LoadScript)].empty()){
  // Identify LoadScript by both error paths, retaining the PE owner of each reference.
  constexpr char parse[]="bg3se::lua::State::LoadScript(): Failed to parse script: ";
  constexpr char execute[]="bg3se::lua::State::LoadScript(): Failed to execute script: ";
  std::vector<unsigned char> diagnostics(rawFunctions.size());
  for(size_t i=0;i<rawFunctions.size();++i){
   auto const& f=rawFunctions[i];
   unsigned char seen=0;
   for(uint32_t at=f.BeginAddress;f.EndAddress-at>=7;++at){
    auto b=image.memory.data()+at;
    if((b[0]&0xf8)!=0x48 || b[1]!=0x8d || (b[2]&0xc7)!=5)continue;
    uint32_t target{};
    if(!image.SignedTarget(at+7,at+3,target))continue;
    if(image.InSection(target,sizeof(parse),IMAGE_SCN_MEM_READ,IMAGE_SCN_MEM_EXECUTE) && image.Text(target,parse))seen|=1;
    if(image.InSection(target,sizeof(execute),IMAGE_SCN_MEM_READ,IMAGE_SCN_MEM_EXECUTE) && image.Text(target,execute))seen|=2;
   }
   if(seen){
    auto root=std::lower_bound(rawFunctions.begin(),rawFunctions.end(),owners[i],
     [](RUNTIME_FUNCTION const& fn,uint32_t r){return fn.BeginAddress<r;});
    diagnostics[static_cast<size_t>(root-rawFunctions.begin())]|=seen;
   }
  }
  unsigned diagnosticOwners=0;
  uint32_t loadStart=0;
  for(size_t i=0;i<diagnostics.size();++i)if(diagnostics[i]==3){++diagnosticOwners;loadStart=rawFunctions[i].BeginAddress;}
  if(diagnosticOwners!=1){why="LoadScript: missing or ambiguous paired diagnostic owner";return false;}
  // Confirm the call and return conventions before selecting the Devel string view.
  auto contains = [&](std::initializer_list<Byte> bytes) {
   for(size_t i=0;i<rawFunctions.size();++i){
    if(owners[i]!=loadStart)continue;
    auto first=image.memory.begin()+rawFunctions[i].BeginAddress;
    auto last=image.memory.begin()+rawFunctions[i].EndAddress;
    if(std::search(first,last,bytes.begin(),bytes.end())!=last)return true;
   }
   return false;
  };
  if(!contains({0x4d,0x8b,0xd0,0x4c,0x8b,0xf2,0x48,0x89,0x54,0x24,0x50,0x4c,0x8b,0xf9}) ||
     !contains({0x48,0x8b,0x7c,0x24,0x50,0x89,0x17,0xc6,0x47,0x04,0x01}) ||
     !contains({0x41,0xc6,0x46,0x04,0x00}) ||
     !contains({0x4d,0x8b,0x09,0x4d,0x8b,0x40,0x08,0x49,0x8b,0x12,0xe8})){
   why="LoadScript: unsupported Devel argument/result ABI";return false;
  }
  static constexpr Form bufferForm{Id::LoadScript,0,nullptr,0,nullptr,0,nullptr,0,true};
  candidates[Slot(Id::LoadScript)].push_back({loadStart,&bufferForm});
  result.scriptBuffer=true;
 }
 auto relationTarget=[&](Candidate const& c,Relation const& rel,uint32_t& target){return image.SignedTarget(c.rva+rel.end,c.rva+rel.offset,target);};
 // Constraint propagation resolves repeated getter templates through their
 // native callers, and checks both outgoing and incoming dependency edges.
 bool changed=true;while(changed){changed=false;
  for(size_t slot=0;slot<candidates.size();++slot){auto& set=candidates[slot];
   auto end=std::remove_if(set.begin(),set.end(),[&](Candidate const& c){
    for(size_t j=0;j<c.form->relationCount;++j){auto rel=c.form->relations[j];uint32_t target{};if(!relationTarget(c,rel,target))return true;
     if(rel.target<Id::TLSIndex){auto const& targets=candidates[Slot(rel.target)];if(std::none_of(targets.begin(),targets.end(),[&](Candidate const& other){return other.rva==target;}))return true;}
     else {int64_t base=static_cast<int64_t>(target)-rel.addend;if(base<=0||base>UINT32_MAX||!image.InSection(static_cast<uint32_t>(base),rel.target==Id::TLSIndex?4:32,IMAGE_SCN_MEM_READ,IMAGE_SCN_MEM_EXECUTE))return true;}
    }
    for(size_t source=0;source<candidates.size();++source){auto const& callers=candidates[source];bool required=false,support=false;
     for(auto const& caller:callers){bool has=false,match=true;for(size_t j=0;j<caller.form->relationCount;++j){auto rel=caller.form->relations[j];if(Slot(rel.target)==slot){has=true;uint32_t target{};if(!relationTarget(caller,rel,target)||target!=c.rva)match=false;}}required=required||has;support=support||(has&&match);}
     if(required&&!support)return true;
    }
    return false;
   });if(end!=set.end()){set.erase(end,set.end());changed=true;}
  }
 }
 // Resolve the requested bindings and their selected forms' dependencies.
 std::vector<Name> needed(requested.begin(),requested.end());
 for(size_t wantedIndex=0;wantedIndex<needed.size();++wantedIndex){auto wanted=needed[wantedIndex];auto slot=Slot(wanted.id);auto const& set=candidates[slot];
  if(set.empty()){if(wanted.id==Id::LifetimeCtor||wanted.id==Id::LifetimeAllocate||wanted.id==Id::FinalizeClass||wanted.id==Id::ProfilerCtor||wanted.id==Id::ProfilerDtor)continue;why="missing instruction anchor: "+std::string(wanted.text);return false;}
  uint32_t at=set[0].rva;for(auto const& c:set)if(c.rva!=at){why="ambiguous instruction anchor: "+std::string(wanted.text);return false;}
  auto form=set[0].form;result.rva[slot]=at;result.forms[slot]=form;
  for(size_t j=0;j<form->relationCount;++j){auto target=form->relations[j].target;if(target>=Id::TLSIndex)continue;
   if(std::none_of(needed.begin(),needed.end(),[&](Name const& n){return n.id==target;})){
    auto name=std::find_if(std::begin(Names),std::end(Names),[&](Name const& n){return n.id==target;});
    if(name==std::end(Names)){why="unnamed binding dependency";return false;}needed.push_back(*name);
   }
  }
  auto boundary=std::lower_bound(functions.begin(),functions.end(),at,[](RUNTIME_FUNCTION const& f,uint32_t r){return f.BeginAddress<r;});
  result.symbols[slot]={at,boundary!=functions.end()&&boundary->BeginAddress==at?boundary->EndAddress-at:form->bytes};
 }
 for(auto const& wanted:needed){auto form=result.forms[Slot(wanted.id)];if(!form)continue;uint32_t start=result.rva[Slot(wanted.id)];
  for(size_t j=0;j<form->relationCount;++j){auto rel=form->relations[j];uint32_t target{};if(!image.SignedTarget(start+rel.end,start+rel.offset,target)){why="dependency bounds";return false;}
   auto slot=Slot(rel.target);if(rel.target<Id::TLSIndex){if(target!=result.rva[slot]){why="dependency mismatch";return false;}}
   else {uint32_t base=static_cast<uint32_t>(static_cast<int64_t>(target)-rel.addend);if(result.rva[slot]&&result.rva[slot]!=base){why="inconsistent native global";return false;}result.rva[slot]=base;}
  }
 }
 return true;
}

}
