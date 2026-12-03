#include "ShaderHunterGuard.h"
#include "ShaderHunterSave.h"
#include "ShaderHunterReload.h"
#include <tlhelp32.h>
#include <string>
#include <vector>

bool Inject(HANDLE process,const std::filesystem::path& dll){
    auto text=dll.wstring();auto bytes=(text.size()+1)*sizeof(wchar_t);auto remote=VirtualAllocEx(process,nullptr,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);if(!remote)return false;
    if(!WriteProcessMemory(process,remote,text.c_str(),bytes,nullptr)){VirtualFreeEx(process,remote,0,MEM_RELEASE);return false;}
    auto thread=CreateRemoteThread(process,nullptr,0,(LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW"),remote,0,nullptr);if(!thread){VirtualFreeEx(process,remote,0,MEM_RELEASE);return false;}
    auto waited=WaitForSingleObject(thread,30000);DWORD result{};if(waited==WAIT_OBJECT_0){GetExitCodeThread(thread,&result);VirtualFreeEx(process,remote,0,MEM_RELEASE);}CloseHandle(thread);return waited==WAIT_OBJECT_0&&result;
}
int wmain(int argc,wchar_t** argv){
    bool save=argc>1&&!wcscmp(argv[1],L"--save-flags"),reload=argc>1&&!wcscmp(argv[1],L"--reload-controls"),reset=argc>1&&!wcscmp(argv[1],L"--reset-uses");bool control=save||reload||reset;DWORD pid=argc>(control?2:1)?wcstoul(argv[control?2:1],nullptr,10):0;if(!pid){auto list=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);PROCESSENTRY32W entry{sizeof(entry)};unsigned matches{};if(Process32FirstW(list,&entry))do{if(!_wcsicmp(entry.szExeFile,L"SyberiaHD.exe")){pid=entry.th32ProcessID;++matches;}}while(Process32NextW(list,&entry));CloseHandle(list);if(matches!=1){fprintf(stderr,"Run exactly one supported Syberia VR session first.\n");return 1;}}
    auto access=control?(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE):(PROCESS_CREATE_THREAD|PROCESS_QUERY_INFORMATION|PROCESS_VM_OPERATION|PROCESS_VM_WRITE|PROCESS_VM_READ|SYNCHRONIZE);auto process=OpenProcess(access,FALSE,pid);if(!process){fprintf(stderr,"Cannot open game PID %lu.\n",pid);return 2;}wchar_t exe[32768];DWORD size=_countof(exe);if(!QueryFullProcessImageNameW(process,0,exe,&size)||!syberia::Supported(exe)){fprintf(stderr,"Unsupported game executable.\n");CloseHandle(process);return 3;}
    wchar_t own[32768];GetModuleFileNameW(nullptr,own,_countof(own));auto root=std::filesystem::path(own).parent_path();std::filesystem::path vr;bool attached{},d3d11{};
    // A performance candidate may load its native hunter from another folder.
    // Follow that module's profile/flag directory for save and panel commands.
    auto modules=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid);MODULEENTRY32W module{sizeof(module)};
    if(modules!=INVALID_HANDLE_VALUE){if(Module32FirstW(modules,&module))do{
        if(!_wcsicmp(module.szModule,L"SyberiaVR.dll"))vr=module.szExePath;
        if(!_wcsicmp(module.szModule,L"SyberiaShaderHunter.dll")){attached=true;root=std::filesystem::path(module.szExePath).parent_path();}
        if(!_wcsicmp(module.szModule,L"d3d11.dll"))d3d11=true;
    }while(Module32NextW(modules,&module));CloseHandle(modules);}
    if(save){auto map=OpenFileMappingW(FILE_MAP_READ,FALSE,(L"Local\\SyberiaVR.ShaderHunter."+std::to_wstring(pid)).c_str());auto data=map?(const syberia::hunter::Shared*)MapViewOfFile(map,FILE_MAP_READ,0,0,0):nullptr;size_t count{};std::string error;bool ok=syberia::hunter::SaveFlagged(root,data,count,error);if(data)UnmapViewOfFile(data);if(map)CloseHandle(map);CloseHandle(process);if(ok)printf("Saved %zu new shader identities to ShaderBlocklist.txt.\n",count);else fprintf(stderr,"%s\n",error.c_str());return ok?0:9;}
    if(reload||reset){auto map=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,(L"Local\\SyberiaVR.ShaderHunter."+std::to_wstring(pid)).c_str());auto data=map?(syberia::hunter::Shared*)MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,0):nullptr;std::string error;bool ok=syberia::hunter::Compatible(data)&&data->gamePid==pid&&data->activation==1;if(ok&&reload)ok=ReloadHunterControls(pid,root,data,error);if(ok&&reset)printf("Reset draw/dispatch use counts for %u shaders; identities, flags and disabled states preserved.\n",syberia::hunter::ResetUses(data));if(!ok)fprintf(stderr,"%s\n",error.empty()?"Compatible active hunter mapping unavailable":error.c_str());if(data)UnmapViewOfFile(data);if(map)CloseHandle(map);CloseHandle(process);return ok?0:9;}
    if(vr.empty()||!d3d11){fprintf(stderr,"Launch the game through Syberia VR with DirectX 11 first.\n");CloseHandle(process);return 4;}
    std::error_code error;std::filesystem::copy_file(vr.parent_path()/L"SyberiaVR.present",root/L"SyberiaShaderHunter.present",std::filesystem::copy_options::overwrite_existing,error);if(error){fprintf(stderr,"Cannot read the existing verified DXGI Present probe.\n");CloseHandle(process);return 5;}
    if(!attached&&!Inject(process,root/L"SyberiaShaderHunter.dll")){fprintf(stderr,"Shader hunter attach failed.\n");CloseHandle(process);return 6;}
    HANDLE mapping{};void* view{};auto until=GetTickCount64()+15000;
    while(GetTickCount64()<until){mapping=OpenFileMappingW(FILE_MAP_READ,FALSE,(L"Local\\SyberiaVR.ShaderHunter."+std::to_wstring(pid)).c_str());if(mapping){view=MapViewOfFile(mapping,FILE_MAP_READ,0,0,80);if(view&&((const uint32_t*)view)[18]==1)break;if(view)UnmapViewOfFile(view);view=nullptr;CloseHandle(mapping);mapping=nullptr;}Sleep(100);}
    bool compatible=view&&(((const uint32_t*)view)[1]==syberia::hunter::Version||((const uint32_t*)view)[1]==1);if(view)UnmapViewOfFile(view);if(mapping)CloseHandle(mapping);CloseHandle(process);if(!view){fprintf(stderr,"Hunter is waiting for a game Present or could not activate. See its hunter.log.\n");return 7;}if(!compatible){fprintf(stderr,"Unsupported hunter protocol.\n");return 9;}
    auto controller=root/L"SyberiaShaderHunterControl.exe";std::wstring command=L"\""+controller.wstring()+L"\" "+std::to_wstring(pid);std::vector<wchar_t> mutableCommand(command.begin(),command.end());mutableCommand.push_back(0);STARTUPINFOW startup{sizeof(startup)};startup.dwFlags=STARTF_USESHOWWINDOW;startup.wShowWindow=SW_SHOWNOACTIVATE;PROCESS_INFORMATION info{};if(!CreateProcessW(controller.c_str(),mutableCommand.data(),nullptr,nullptr,FALSE,0,nullptr,root.c_str(),&startup,&info)){fprintf(stderr,"Cannot open shader hunter controls.\n");return 8;}CloseHandle(info.hThread);CloseHandle(info.hProcess);printf("Shader hunter attached to PID %lu. Num4/6 test previous/next; Num5 toggle; Num7 keep and next; Num8 undo; Num9 flag; Num0 restore.\n",pid);return 0;
}
