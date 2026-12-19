#pragma once
#define NOMINMAX
#include <windows.h>
#include "calibration.h"
#include <algorithm>
#include <cstring>
using Byte=unsigned char;
// Resolve the Lua bindings required by the plugin.
#include "vendor/se_resolver/runtime_resolver.h"
struct SeResolution {
 std::array<uint32_t,size_t(RuntimeResolver::Id::Count)> rva{};
 uint32_t initializeSlot=0,timestamp=0,imageSize=0;
};
inline SeResolution ResolveSe(std::filesystem::path const& path) {
 using namespace RuntimeResolver;
 auto raw=ReadBytes(path);
 auto fail=[](char const* message){throw std::runtime_error(message);};
 IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
 if(raw.size()<sizeof(dos))fail("Short SE image");memcpy(&dos,raw.data(),sizeof(dos));
 if(dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<0||size_t(dos.e_lfanew)>raw.size()||sizeof(nt)>raw.size()-size_t(dos.e_lfanew))fail("Invalid SE header");
 memcpy(&nt,raw.data()+dos.e_lfanew,sizeof(nt));
 if(nt.Signature!=IMAGE_NT_SIGNATURE||nt.OptionalHeader.SizeOfImage>256*1024*1024||nt.OptionalHeader.SizeOfImage<nt.OptionalHeader.SizeOfHeaders||nt.OptionalHeader.SizeOfHeaders>raw.size())fail("SE image bounds");
 size_t table=size_t(dos.e_lfanew)+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+nt.FileHeader.SizeOfOptionalHeader;
 if(table>raw.size()||nt.FileHeader.NumberOfSections>96||size_t(nt.FileHeader.NumberOfSections)*sizeof(IMAGE_SECTION_HEADER)>raw.size()-table)fail("SE section table bounds");
 std::vector<Byte> mapped(nt.OptionalHeader.SizeOfImage);memcpy(mapped.data(),raw.data(),nt.OptionalHeader.SizeOfHeaders);
 Image image;image.memory=mapped;image.pointerBase=nt.OptionalHeader.ImageBase;
 for(unsigned i=0;i<nt.FileHeader.NumberOfSections;++i){IMAGE_SECTION_HEADER s{};memcpy(&s,raw.data()+table+i*sizeof(s),sizeof(s));
  if(s.PointerToRawData>raw.size()||s.SizeOfRawData>raw.size()-s.PointerToRawData||s.VirtualAddress>mapped.size()||s.SizeOfRawData>mapped.size()-s.VirtualAddress)fail("SE section bounds");
  memcpy(mapped.data()+s.VirtualAddress,raw.data()+s.PointerToRawData,s.SizeOfRawData);
  image.sections.push_back({s.VirtualAddress,std::max(s.Misc.VirtualSize,s.SizeOfRawData),s.Characteristics});
 }
 constexpr Name bindings[]={{Id::ClientInitialize,"ClientState::Initialize"},{Id::LoadScript,"State::LoadScript"},{Id::SetTop,"lua_settop"},{Id::PushString,"lua_pushstring"},{Id::PushClosure,"lua_pushcclosure"},{Id::SetTable,"lua_settable"},{Id::CheckStack,"lua_checkstack"},{Id::Index,"index2addr"},{Id::ToLString,"lua_tolstring"}};
 constexpr Name poseBindings[]={{Id::GetRawObject,"ObjectProxy::GetRaw"},{Id::FixedStringText,"FixedString::GetString"}};
 std::vector<Name> combined(std::begin(bindings),std::end(bindings));
 combined.insert(combined.end(),std::begin(poseBindings),std::end(poseBindings));
 Resolution resolved;std::string why;
 if(!ValidateImage(image,why))throw std::runtime_error("Audio2Face binding resolver: "+why);
 if(!Discover(image,resolved,why,combined)){
  // Keep speech operational if only the optional pose bindings are unavailable.
  resolved=Resolution{};why.clear();
  if(!Discover(image,resolved,why,bindings))throw std::runtime_error("Audio2Face binding resolver: "+why);
 }
 SeResolution out;out.rva=resolved.rva;out.timestamp=nt.FileHeader.TimeDateStamp;out.imageSize=nt.OptionalHeader.SizeOfImage;
 // Select the unique read-only virtual table whose first slot is the validated
 // client initializer and whose following slot is executable. No fixed RVA or
 // SE-owned object displacement is used here; a second candidate is rejected.
 auto initialize=image.pointerBase+out.rva[Slot(Id::ClientInitialize)];
 for(auto const& s:image.sections){if(!(s.flags&IMAGE_SCN_MEM_READ)||(s.flags&(IMAGE_SCN_MEM_WRITE|IMAGE_SCN_MEM_EXECUTE)))continue;
  for(uint32_t n=0;n+16<=s.bytes;n+=8){uint64_t entry{},next{};uint32_t nextFunction{};auto at=s.rva+n;
   if(!image.Read(at,entry)||entry!=initialize||!image.Read(at+8,next)||!image.Pointer(next,nextFunction)||!image.InSection(nextFunction,1,IMAGE_SCN_MEM_EXECUTE))continue;
   if(out.initializeSlot)fail("Ambiguous client Initialize virtual slot");out.initializeSlot=at;
  }
 }
 if(!out.initializeSlot)fail("Client Initialize virtual slot unavailable");return out;
}
