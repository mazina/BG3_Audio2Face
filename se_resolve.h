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
 bool scriptBuffer=false;
 uint32_t timestamp=0,imageSize=0;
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
 constexpr Name bindings[]={{Id::LoadScript,"State::LoadScript"},{Id::SetTop,"lua_settop"},{Id::PushString,"lua_pushstring"},{Id::PushClosure,"lua_pushcclosure"},{Id::SetTable,"lua_settable"},{Id::CheckStack,"lua_checkstack"},{Id::Index,"index2addr"},{Id::ToLString,"lua_tolstring"}};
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
 SeResolution out;out.rva=resolved.rva;out.scriptBuffer=resolved.scriptBuffer;out.timestamp=nt.FileHeader.TimeDateStamp;out.imageSize=nt.OptionalHeader.SizeOfImage;
 return out;
}
