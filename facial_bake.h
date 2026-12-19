#pragma once
#include <windows.h>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>

namespace FacialBake {
inline void ValidateId(std::string_view id) {
    if (id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string_view::npos)
        throw std::invalid_argument("Expected 32 lowercase hex digits for bake ID");
}

// Constructed on first use outside DllMain. One writer owns the capture mailbox.
class Launcher {
    std::mutex mutex;
    HANDLE process=nullptr, cancel=nullptr;
    std::string current;
    DWORD code=0;

    void refresh() {
        if (!process || WaitForSingleObject(process,0)!=WAIT_OBJECT_0) return;
        if (!GetExitCodeProcess(process,&code)) code=ERROR_GEN_FAILURE;
        CloseHandle(process);
        CloseHandle(cancel);
        process=cancel=nullptr;
    }
public:
    void start(std::filesystem::path const& assets, std::string_view id) {
        ValidateId(id);
        std::lock_guard lock(mutex);
        refresh();
        if (process) throw std::runtime_error("A facial bake worker is already running");
        auto folder=assets/L"Authoring";
        auto worker=folder/L"FacialBakeWorker.exe";
        if (!worker.is_absolute() || !std::filesystem::is_regular_file(worker))
            throw std::runtime_error("Install the Audio2Face Authoring folder first");
        std::wstring token(id.begin(),id.end());
        auto eventName=L"Local\\MazzleFacialBake-"+token;
        auto args=L"\""+worker.wstring()+L"\" "+token;
        STARTUPINFOW si{};
        si.cb=sizeof(si);
        si.dwFlags=STARTF_USESHOWWINDOW;
        si.wShowWindow=SW_HIDE;
        PROCESS_INFORMATION pi{};
        current.assign(id);
        cancel=CreateEventW(nullptr,TRUE,FALSE,eventName.c_str());
        if (!cancel || GetLastError()==ERROR_ALREADY_EXISTS) {
            if (cancel) CloseHandle(cancel);
            cancel=nullptr;
            current.clear();
            throw std::runtime_error("Cannot reserve facial bake job");
        }
        if (!CreateProcessW(worker.c_str(),args.data(),nullptr,nullptr,FALSE,
                            CREATE_NO_WINDOW,nullptr,folder.c_str(),&si,&pi)) {
            auto err=GetLastError();
            CloseHandle(cancel);
            cancel=nullptr;
            current.clear();
            throw std::runtime_error("FacialBakeWorker start failed, Windows error "+std::to_string(err));
        }
        CloseHandle(pi.hThread);
        process=pi.hProcess;
    }
    std::string status(std::string_view id) {
        ValidateId(id);
        std::lock_guard lock(mutex);
        refresh();
        if (id!=current) return "missing";
        if (process) return "running";
        if (code==0) return "finished";
        if (code==2) return "cancelled";
        return "failed:"+std::to_string(code);
    }
    void stop(std::string_view id={}) {
        std::lock_guard lock(mutex);
        refresh();
        if (process && (id.empty() || id==current)) SetEvent(cancel);
    }
};
inline Launcher& Instance() {
    static Launcher launcher;
    return launcher;
}
}
