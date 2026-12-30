#include "deferred_startup.h"
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <share.h>
#include <atomic>
#include "service.h"
#include "performance.h"
#include "se_resolve.h"
#include "native_diagnostics.h"
#include "vendor/se_api.h"
#include "vendor/runtime_module.h"
#include "vendor/se_abi.h"
#include "vendor/lua_value.h"
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
static Byte* seBase;static HINSTANCE module;static std::atomic_flag started=ATOMIC_FLAG_INIT;static CalibrationService* service;static InferenceService* inference;static FILE* logFile;static std::mutex logMutex;
static void Log(std::string const&text){std::lock_guard lock(logMutex);if(logFile){fprintf(logFile,"%llu %s\n",GetTickCount64(),text.c_str());fflush(logFile);}}
static constexpr char Audio2FaceVersion[] = "1.3.2";

static void ReportStartup(const std::string& message) {
    const std::string versionedMessage = std::string("v") + Audio2FaceVersion + " " + message;
    WriteStartupConsole(versionedMessage.c_str());
    Log(versionedMessage);
}

template<class T>T& Field(void*p,size_t offset){return *reinterpret_cast<T*>(static_cast<Byte*>(p)+offset);}
template<class F>F Se(uintptr_t rva){return reinterpret_cast<F>(seBase+rva);}
struct SeString {union{char const*ptr;char inlineData[16];};uint32_t size,capacity;};struct OptionalInt {int value;bool hasValue;Byte padding[3];};
static SeString Borrow(char const*t){SeString s{};s.size=uint32_t(strlen(t));if(s.size<=15){memcpy(s.inlineData,t,s.size+1);s.capacity=15;}else{s.ptr=t;s.capacity=s.size;}return s;}
static TValue* At(void*L,int i){return Se<TValue*(*)(void*,int)>(RVA_Index)(L,i);}
static int Top(void*L){return int((Field<Byte*>(L,SeAbi::LuaTop)-Field<Byte*>(Field<void*>(L,SeAbi::LuaCallInfo),0))/16)-1;}
static void SetTop(void*L,int n){Se<void(*)(void*,int)>(RVA_SetTop)(L,n);}
static void PushText(void*L,std::string const&s){Se<void(*)(void*,char const*)>(RVA_PushString)(L,s.c_str());}
static void PushInt(void*L,uint64_t n){auto p=Field<TValue*>(L,SeAbi::LuaTop);p->integer=int64_t(n);p->tag=19;Field<TValue*>(L,SeAbi::LuaTop)=p+1;}
static void PushNil(void*L){auto p=Field<TValue*>(L,SeAbi::LuaTop);p->integer=0;p->tag=0;Field<TValue*>(L,SeAbi::LuaTop)=p+1;}
static uintptr_t rvaToLString=0;
static std::string_view String(void*L,int i){size_t length=0;auto text=Se<char const*(*)(void*,int,size_t*)>(rvaToLString)(L,i,&length);if(!text||length>32*1024*1024)throw std::runtime_error("String argument required, at most 32 MiB");return {text,length};}static uint64_t Integer(void*L,int i){auto v=At(L,i);if(v->tag!=19||v->integer<=0)throw std::runtime_error("Positive integer request id required");return uint64_t(v->integer);}
template<class F>int Safe(void*L,F f){try{return f();}catch(std::exception const&e){PushNil(L);PushText(L,e.what());return 2;}}
#include "blueprint_index.h"
static std::filesystem::path blueprintModsDirectory;

// Starts on demand. Subsequent calls (including Lua resets) reuse the process-wide index.
static int BlueprintOwners(void* L) {
    return Safe(L, [&] {
        static auto index = std::async(std::launch::async, BlueprintIndex::Scan, blueprintModsDirectory).share();
        if (index.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            PushNil(L);
            return 1;
        }
        const auto& owners = index.get();
        Json result = Json::array();
        auto folders = Json::parse(String(L,1));
        if (!folders.is_array()) throw std::runtime_error("Expected an array of enabled module folders");
        for (const auto& item : folders) {
            auto folder = item.get<std::string>();
            auto wide = std::filesystem::u8path(folder).wstring();
            for (const auto& owner : owners) {
                auto other = std::filesystem::u8path(owner).wstring();
                if (CompareStringOrdinal(wide.c_str(), -1, other.c_str(), -1, TRUE) == CSTR_EQUAL) {
                    result.push_back(folder);
                    break;
                }
            }
        }
        PushText(L,result.dump());
        return 1;
    });
}
#include "file_conflicts_binding.inl"
static int Diagnostics(void* L) {
    return Safe(L,[&] {
        auto result = InferenceDiagnostics();
        result["state"] = inference->status().at("state");
        result["calibration_state"] = service->status().at("state");
        NativeDiagnostics::calibration.append(result, "calibration_failure");
        result["schema"] = 1;
        result["version"] = Audio2FaceVersion;
        result["se_target"] = 34;
        NativeDiagnostics::worker.append(result);
        PushText(L,result.dump(-1,' ',false,Json::error_handler_t::replace));
        return 1;
    });
}
static int Status(void*L){return Safe(L,[&]{PushText(L,service->status().dump());return 1;});}
static int Prepare(void*L){return Safe(L,[&]{if(Top(L)!=2)throw std::runtime_error("Prepare requires mesh and registered skeleton GR2 bytes");PushInt(L,service->prepare(String(L,1),String(L,2)));return 1;});}
static int Poll(void*L){return Safe(L,[&]{PushText(L,service->poll(Integer(L,1)).dump());return 1;});}
static int Cancel(void*L){return Safe(L,[&]{service->cancel(Integer(L,1));return 0;});}
static int Hash(void*L){return Safe(L,[&]{auto s=String(L,1);PushText(L,Sha256({reinterpret_cast<Byte const*>(s.data()),s.size()}));return 1;});}

static int Provider(void*L){return Safe(L,[&]{PushText(L,InferenceStatus().dump());return 1;});}
static int Infer(void*L){return Safe(L,[&]{PushInt(L,inference->prepare(String(L,1),Json::object()));return 1;});}
static int InferFile(void*L){return Safe(L,[&]{PushInt(L,inference->prepare({},{{"path",std::string(String(L,1))}}));return 1;});}
static int InferStream(void*L){return Safe(L,[&]{auto source=Json::parse(String(L,1));source["stream"]=true;PushInt(L,inference->prepare({},source));return 1;});}
static int PollInference(void*L){return Safe(L,[&]{PushText(L,inference->pollText(Integer(L,1),false));return 1;});}
static int PollInferenceCompact(void*L){return Safe(L,[&]{PushText(L,inference->pollText(Integer(L,1),true));return 1;});}
static int CancelInference(void*L){return Safe(L,[&]{inference->cancel(Integer(L,1));return 0;});}
static int InferenceState(void*L){return Safe(L,[&]{PushText(L,inference->status().dump());return 1;});}
static bool useScriptBuffer;
static OptionalInt Load(void*state,char const*text){
 if (useScriptBuffer) {
    struct ScriptBuffer { const char* data; size_t size; };
    constexpr char label[] = "NativeAudio2FaceBindings";
    ScriptBuffer code{text, strlen(text)}, name{label, sizeof(label)-1};
    OptionalInt result{};
    Se<OptionalInt*(*)(void*, OptionalInt*, const ScriptBuffer*, const ScriptBuffer*, int)>(RVA_LoadScript)(
        state, &result, &code, &name, 0);
    return result;
 }
 auto code=Borrow(text),name=Borrow("NativeAudio2FaceBindings");OptionalInt ret{};Se<OptionalInt*(*)(void*,OptionalInt*,SeString const*,SeString const*,int)>(RVA_LoadScript)(state,&ret,&code,&name,0);return ret;}
static void Bind(void*L,char const*n,int(*fn)(void*)){PushText(L,n);Se<void(*)(void*,int(*)(void*),int)>(RVA_PushClosure)(L,fn,0);Se<void(*)(void*,int)>(RVA_SetTable)(L,-3);}
#include "client_timeline.h"
#include "client_timeline_binding.inl"
#include "facial_bake_binding.inl"
#include "pose_snapshot.inl"

static void InitializeState(lua_State* L){service->reset();inference->reset();
 // SE LuaExtraSpace is State* followed by LifetimeHandle, per LuaBinding.h.
 void* state=Field<void*>(reinterpret_cast<Byte*>(L)-2*sizeof(void*),0);
 int top=Top(L);if(!Se<int(*)(void*,int)>(RVA_CheckStack)(L,64)){throw std::runtime_error("Failed to reserve Lua binding stack");}try{auto r=Load(state,"local a={};rawset(Ext,'Audio2Face',a);return a");if(!r.hasValue||r.value!=1)throw std::runtime_error("Cannot create native API table");Bind(L,"StartOverrideScan",StartOverrideScan);Bind(L,"ReadOverrideScan",ReadOverrideScan);Bind(L,"BlueprintOwners",BlueprintOwners);Bind(L,"Status",Status);Bind(L,"Diagnostics",Diagnostics);Bind(L,"Prepare",Prepare);Bind(L,"Poll",Poll);Bind(L,"Cancel",Cancel);Bind(L,"Hash",Hash);Bind(L,"InferenceStatus",Provider);Bind(L,"Infer",Infer);Bind(L,"InferFile",InferFile);Bind(L,"InferStream",InferStream);Bind(L,"PollInference",PollInference);Bind(L,"PollInferenceCompact",PollInferenceCompact);Bind(L,"CancelInference",CancelInference);Bind(L,"InferenceState",InferenceState);Bind(L,"ReadPose",PoseSnapshot::Read);Bind(L,"StartBake",StartBake);Bind(L,"BakeStatus",BakeStatus);Bind(L,"CancelBake",CancelBake);BindClientTimeline(state,L);ReportStartup("LOADED: Client Audio2Face API initialized");}catch(...){SetTop(L,top);throw;}SetTop(L,top);}
static bg3api::SERegisterLuaStateChangeCallbackProc* registerStateChange;
static bg3api::SEScheduleCallbackOnThreadProc* scheduleOnThread;
static bg3api::SEEnterLuaVMProc* enterVM;
static bg3api::SEExitLuaVMProc* exitVM;
static lua_State* boundState;
static bool servicesReady;
static std::atomic_flag attached=ATOMIC_FLAG_INIT;

template<class T>static T* Export(HMODULE owner,char const* name){
 auto fn=reinterpret_cast<T*>(GetProcAddress(owner,name));
 if(!fn)throw std::runtime_error(std::string("Required SE native export missing: ")+name);
 return fn;
}
static void PrepareServices(){
 if(servicesReady)return;
 auto candidate=reinterpret_cast<HMODULE>(seBase);
 auto resolved=ResolveSe(RuntimeModule::ModulePath(candidate));
 auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(seBase);
 auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(seBase+dos->e_lfanew);
 if(nt->FileHeader.TimeDateStamp!=resolved.timestamp||nt->OptionalHeader.SizeOfImage!=resolved.imageSize)
  throw std::runtime_error("Loaded SE image differs from resolved file");
 using namespace RuntimeResolver;
 RVA_GetRawObject=resolved.rva[Slot(Id::GetRawObject)];
 RVA_StructRegistry=resolved.rva[Slot(Id::StructRegistry)];
 RVA_FixedStringText=resolved.rva[Slot(Id::FixedStringText)];
 useScriptBuffer=resolved.scriptBuffer; rvaToLString=resolved.rva[Slot(Id::ToLString)];RVA_LoadScript=resolved.rva[Slot(Id::LoadScript)];RVA_SetTop=resolved.rva[Slot(Id::SetTop)];RVA_Index=resolved.rva[Slot(Id::Index)];RVA_PushString=resolved.rva[Slot(Id::PushString)];RVA_PushClosure=resolved.rva[Slot(Id::PushClosure)];RVA_SetTable=resolved.rva[Slot(Id::SetTable)];RVA_CheckStack=resolved.rva[Slot(Id::CheckStack)];
 auto assetsPath=std::filesystem::path(RuntimeModule::ModulePath(module)).parent_path()/"MazzleAudio2Face";
 PWSTR appData=nullptr;
 if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&appData)))throw std::runtime_error("LocalAppData unavailable");
 blueprintModsDirectory=std::filesystem::path(appData)/"Larian Studios"/"Baldur's Gate 3"/"Mods";
 auto cachePath=std::filesystem::path(appData)/"Larian Studios"/"Baldur's Gate 3"/"Script Extender"/"Mazzle_Lib"/"ScriptExtender"/"audio2face"/"native-cache";
 CoTaskMemFree(appData);
 ConfigureInferenceAssets(assetsPath, Log);
 auto newInference=std::make_unique<InferenceService>(assetsPath);
 auto newService=std::make_unique<CalibrationService>(assetsPath/"canonical.a2fbin",cachePath);
 // Detached workers own process-lifetime services; never destroy a running worker.
 inference=newInference.release();service=newService.release();servicesReady=true;
 inference->start();service->start();
 Log("Native services started through SE native API");
}
static void BindState(lua_State* L){
 if(!L||L==boundState)return;
 PrepareServices();InitializeState(L);boundState=L;
}
static void StateChanged(bg3api::APIContext context,bg3api::APILuaStateEvent event,lua_State* L,void*){
 if(context!=bg3api::APIContext::Client)return;
 try{
  if(event==bg3api::APILuaStateEvent::Loading){Log("SE native API: client Loading");BindState(L);}
  else if(event==bg3api::APILuaStateEvent::Unloaded){FacialBake::Instance().stop();boundState=nullptr;Log("SE native API: client Unloaded");}
 }catch(std::exception const& e){ReportStartup(std::string("FAILED native lifecycle: ")+e.what());}
}
static void AttachExistingState(void*){
 // Registered first: Loading wins if it occurs before this queued catch-up.
 auto L=enterVM(bg3api::APIContext::Client);
 if(!L)return;
 try{BindState(L);}catch(std::exception const& e){ReportStartup(std::string("FAILED native catch-up: ")+e.what());}
 exitVM(L);
}
static void ExtenderLoaded(HMODULE owner,void*){
 if(attached.test_and_set())return;
 try{
  auto version=Export<bg3api::SEGetAPIVersionProc>(owner,"SEGetAPIVersion")();
  if(!bg3api::IsAPIVersionCompatible(version,bg3api::APIVersion::VerInitial))throw std::runtime_error("Incompatible SE native API version");
  registerStateChange=Export<bg3api::SERegisterLuaStateChangeCallbackProc>(owner,"SERegisterLuaStateChangeCallback");
  scheduleOnThread=Export<bg3api::SEScheduleCallbackOnThreadProc>(owner,"SEScheduleCallbackOnThread");
  enterVM=Export<bg3api::SEEnterLuaVMProc>(owner,"SEEnterLuaVM");
  exitVM=Export<bg3api::SEExitLuaVMProc>(owner,"SEExitLuaVM");
  seBase=reinterpret_cast<Byte*>(owner);
  registerStateChange(StateChanged,nullptr);
  scheduleOnThread(bg3api::APIContext::Client,AttachExistingState,nullptr);
  Log("SE native API 1.x lifecycle registered; no Initialize hook installed");
 }catch(std::exception const& e){ReportStartup(std::string("FAILED native API attachment: ")+e.what());}
}
static void Start(){
 HMODULE pinned{};
 if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&Start),&pinned))throw std::runtime_error("Cannot pin process-lifetime native module");
 PWSTR appData=nullptr;
 if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&appData)))throw std::runtime_error("LocalAppData unavailable");
 std::filesystem::path root=std::filesystem::path(appData)/"Larian Studios"/"Baldur's Gate 3"/"Script Extender";
 CoTaskMemFree(appData);std::filesystem::create_directories(root);
 logFile=_wfsopen((root/"MazzleNativeAudio2Face.log").c_str(),L"w",_SH_DENYNO);
 auto updater=GetModuleHandleW(L"DWrite.dll");
 auto notify=updater?reinterpret_cast<bg3api::SEUpdaterNotifyWhenLoadedProc*>(GetProcAddress(updater,"SEUpdaterNotifyWhenLoaded")):nullptr;
 if(notify){Log("Waiting for updater native load notification");notify(ExtenderLoaded,nullptr);return;}
 // The installed legacy updater lacks notifications even when it loads new SE.
 // Preserve the proven bounded discovery only for that known loader variant.
 Log("Legacy updater: bounded module discovery, then SE native API");
 RuntimeModule::Finder finder;bool ambiguous=false;
 auto candidate=RuntimeModule::WaitForModule(finder,ambiguous,[]{Sleep(100);});
 if(ambiguous||!candidate.module)throw std::runtime_error("Script Extender module unavailable or ambiguous; native API not attached");
 ExtenderLoaded(candidate.module,nullptr);
}
static void InitializeDeferred(){if(started.test_and_set())return;try{Start();}catch(std::exception const&e){ReportStartup(std::string("FAILED: ")+e.what());OutputDebugStringA(e.what());}}
extern "C" __declspec(dllexport) void Init(){DeferredStartup::Schedule(InitializeDeferred);}
BOOL WINAPI DllMain(HINSTANCE instance,DWORD reason,LPVOID){if(reason==DLL_PROCESS_ATTACH){module=instance;DisableThreadLibraryCalls(instance);}return TRUE;}
