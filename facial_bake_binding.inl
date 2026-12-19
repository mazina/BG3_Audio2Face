#include "facial_bake.h"
static int StartBake(void* L) {
    return Safe(L,[&]{
        auto folder=std::filesystem::path(RuntimeModule::ModulePath(module)).parent_path()/"MazzleAudio2Face";
        FacialBake::Instance().start(folder,String(L,1));
        PushText(L,"running");
        return 1;
    });
}
static int BakeStatus(void* L) {
    return Safe(L,[&]{
        PushText(L,FacialBake::Instance().status(String(L,1)));
        return 1;
    });
}
static int CancelBake(void* L) {
    return Safe(L,[&]{
        auto id=String(L,1);
        FacialBake::ValidateId(id);
        FacialBake::Instance().stop(id);
        return 0;
    });
}
