#pragma once
#include "ShaderHunterControls.h"
#include <commctrl.h>

// Replace only our controller process. The loaded hunter, game, shader IDs,
// captured bytecode and flag records remain in the same running session.
inline bool ReloadHunterControls(DWORD gamePid, const std::filesystem::path& root,
                                 syberia::hunter::Shared* shared, std::string& error) {
    using namespace syberia::hunter;
    auto entries = ShaderEntries(shared);
    auto controller = root / L"SyberiaShaderHunterControl.exe";
    if (!entries || !std::filesystem::is_regular_file(controller)) { error = "Compatible hunter controls are unavailable"; return false; }
    struct Window { HWND handle{}; DWORD pid{}; unsigned count{}; } old;
    EnumWindows([](HWND window, LPARAM argument) -> BOOL {
        wchar_t name[128]{}; GetClassNameW(window, name, _countof(name));
        if (!wcscmp(name, L"SyberiaShaderHunterControl")) {
            auto& found = *(Window*)argument; found.handle = window;
            GetWindowThreadProcessId(window, &found.pid); ++found.count;
        }
        return TRUE;
    }, (LPARAM)&old);
    if (old.count > 1) { error = "More than one hunter panel is open; refusing an ambiguous reload"; return false; }
    uint32_t selected{}; int filter{};
    if (old.handle) {
        DWORD_PTR value{};
        if (SendMessageTimeoutW(GetDlgItem(old.handle, 120), CB_GETCURSEL, 0, 0, SMTO_ABORTIFHUNG, 300, &value)) filter=int(value);
        EnumChildWindows(old.handle, [](HWND child, LPARAM argument) -> BOOL {
            wchar_t name[80]{}, text[256]{}; GetClassNameW(child, name, _countof(name));
            if (!wcscmp(name, L"Static")) {
                DWORD_PTR result{};
                if (SendMessageTimeoutW(child, WM_GETTEXT, _countof(text), (LPARAM)text, SMTO_ABORTIFHUNG, 300, &result) && text[0] == L'#')
                    *(uint32_t*)argument = wcstoul(text + 1, nullptr, 10);
            }
            return TRUE;
        }, (LPARAM)&selected);
    }
    if (filter < 0 || filter > 6) filter = 0;
    auto count = shared->count.load(std::memory_order_acquire);
    std::vector<uint32_t> disabled(count);
    for (uint32_t i=0; i<count; ++i) disabled[i]=entries[i].disabled.load();
    if (old.handle) {
        auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,old.pid);
        wchar_t image[32768]{}; DWORD length=_countof(image);
        if (!process || !QueryFullProcessImageNameW(process,0,image,&length) ||
            _wcsicmp(std::filesystem::path(image).filename().c_str(),L"SyberiaShaderHunterControl.exe")) {
            if(process)CloseHandle(process);error="Cannot verify the old hunter controller";return false;
        }
        DWORD_PTR result{};
        bool closed=SendMessageTimeoutW(old.handle,WM_CLOSE,0,0,SMTO_ABORTIFHUNG,2000,&result)!=0;
        if(closed)closed=WaitForSingleObject(process,5000)==WAIT_OBJECT_0;
        CloseHandle(process);
        if(!closed){error="Cannot close the old hunter panel normally";return false;}
    }
    uint32_t disabledCount{};
    auto current=shared->count.load(std::memory_order_acquire);
    for(uint32_t i=0;i<current;++i){if(i<disabled.size())entries[i].disabled=disabled[i];if(entries[i].disabled.load())++disabledCount;}
    shared->disabledCount=disabledCount;shared->leaseUntil=GetTickCount64()+5000;
    std::wstring command=L"\""+controller.wstring()+L"\" "+std::to_wstring(gamePid)+L" "+std::to_wstring(selected)+L" "+std::to_wstring(filter)+L" 1 0 0";
    STARTUPINFOW startup{sizeof(startup)};startup.dwFlags=STARTF_USESHOWWINDOW;startup.wShowWindow=SW_SHOWNOACTIVATE;PROCESS_INFORMATION info{};
    if(!CreateProcessW(controller.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,root.c_str(),&startup,&info)){error="Cannot start the updated hunter panel";return false;}
    WaitForInputIdle(info.hProcess,5000);DWORD code{};GetExitCodeProcess(info.hProcess,&code);CloseHandle(info.hThread);CloseHandle(info.hProcess);
    if(code!=STILL_ACTIVE){error="Updated hunter panel exited with code "+std::to_string(code);return false;}
    printf("Reloaded hunter controls for game PID %lu; protocol %u, %u shader identities and %u disabled selections preserved. Num1 resets use counts; hold Num4/6 to step every 500 ms.\n",gamePid,shared->version,current,disabledCount);
    return true;
}
