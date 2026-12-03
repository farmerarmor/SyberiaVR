#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <bcrypt.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include "FrameTraceCollector.h"
static std::string Hash(const std::filesystem::path& file){
    BCRYPT_ALG_HANDLE algorithm{};BCRYPT_HASH_HANDLE hash{};DWORD objectSize{},used{};std::string result;
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return {};
    BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,(PUCHAR)&objectSize,sizeof(objectSize),&used,0);std::vector<unsigned char> object(objectSize),buffer(1024*1024);unsigned char digest[32]{};
    if(BCryptCreateHash(algorithm,&hash,object.data(),objectSize,nullptr,0,0)>=0){
        std::ifstream input(file,std::ios::binary);bool ok=input.good();while(ok&&input){input.read((char*)buffer.data(),buffer.size());auto n=input.gcount();if(n&&BCryptHashData(hash,buffer.data(),(ULONG)n,0)<0)ok=false;}
        if(ok&&BCryptFinishHash(hash,digest,sizeof(digest),0)>=0){char hex[3];for(auto b:digest){sprintf_s(hex,"%02X",b);result+=hex;}}
        BCryptDestroyHash(hash);
    }BCryptCloseAlgorithmProvider(algorithm,0);return result;
}
static bool Supported(const std::filesystem::path& folder){
    struct File {const wchar_t* name;const char* hash;};
    const File files[]={{L"SyberiaHD.exe","D0D1ED7DEC8AD205A20F5B065D1AB21AEA119B80734EEF7719139F737DAF763C"},{L"UnityPlayer.dll","43FB0AEA1B80C74963DAE88EC7FC1C3C1993D893CE94D12972000FCC9B653AD1"},{L"GameAssembly.dll","6CF2CBB8344093277B9EC287FE532944BD50F878391986302CC9EAEB5EF0F664"},{L"SyberiaHD_Data\\il2cpp_data\\Metadata\\global-metadata.dat","A63F21BDE499F742E24E179E64A8DCF1CA53EBB5F074B75678A7AE95A928B764"}};
    for(auto& f:files)if(Hash(folder/f.name)!=f.hash){fwprintf(stderr,L"Unsupported or modified game file: %ls\n",f.name);return false;}return true;
}
static bool Probe(const std::filesystem::path& output){
    WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"SyberiaVRProbe";RegisterClassW(&wc);
    HWND window=CreateWindowW(wc.lpszClassName,L"",WS_OVERLAPPED,0,0,32,32,nullptr,nullptr,wc.hInstance,nullptr);
    DXGI_SWAP_CHAIN_DESC desc{};desc.BufferDesc.Width=32;desc.BufferDesc.Height=32;desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=1;desc.OutputWindow=window;desc.Windowed=TRUE;desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swap{};ID3D11Device* device{};ID3D11DeviceContext* context{};bool ok=false;
    if(SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&desc,&swap,&device,nullptr,&context))){
        auto target=(*(uintptr_t**)swap)[8];HMODULE owner{};GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCWSTR)target,&owner);
        if(owner==GetModuleHandleW(L"dxgi.dll")){auto dos=(IMAGE_DOS_HEADER*)owner;auto nt=(IMAGE_NT_HEADERS*)((char*)owner+dos->e_lfanew);std::ofstream f(output);f<<std::hex<<(target-(uintptr_t)owner)<<" "<<nt->FileHeader.TimeDateStamp<<" "<<nt->OptionalHeader.SizeOfImage<<"\n";ok=f.good();}
        swap->Release();context->Release();device->Release();
    }DestroyWindow(window);UnregisterClassW(wc.lpszClassName,wc.hInstance);return ok;
}
static bool Inject(HANDLE process,const std::filesystem::path& dll){
    auto path=dll.wstring();size_t size=(path.size()+1)*sizeof(wchar_t);auto remote=VirtualAllocEx(process,nullptr,size,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);if(!remote)return false;
    if(!WriteProcessMemory(process,remote,path.c_str(),size,nullptr)){VirtualFreeEx(process,remote,0,MEM_RELEASE);return false;}
    auto thread=CreateRemoteThread(process,nullptr,0,(LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW"),remote,0,nullptr);if(!thread){VirtualFreeEx(process,remote,0,MEM_RELEASE);return false;}
    DWORD wait=WaitForSingleObject(thread,30000),code{};if(wait==WAIT_OBJECT_0){GetExitCodeThread(thread,&code);VirtualFreeEx(process,remote,0,MEM_RELEASE);}CloseHandle(thread);return wait==WAIT_OBJECT_0&&code;
}
static bool AlreadyRunning(const std::filesystem::path& game){
    auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(snapshot==INVALID_HANDLE_VALUE)return true;
    bool found=false;PROCESSENTRY32W entry{sizeof(entry)};
    if(Process32FirstW(snapshot,&entry))do{
        if(_wcsicmp(entry.szExeFile,game.filename().c_str()))continue;
        auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ProcessID);
        if(!process){found=true;break;}
        wchar_t path[32768];DWORD length=32768;
        found=!QueryFullProcessImageNameW(process,0,path,&length)||!_wcsicmp(path,game.c_str());CloseHandle(process);
        if(found)break;
    }while(Process32NextW(snapshot,&entry));
    CloseHandle(snapshot);return found;
}
int wmain(int argc,wchar_t** argv){
    if(argc==4&&!wcscmp(argv[1],L"--trace-collect"))return frametrace::Collect(wcstoul(argv[2],nullptr,10),std::filesystem::path(argv[3]));
    if(argc<3){fwprintf(stderr,L"Usage: SyberiaVRLauncher <SyberiaHD.exe> <SyberiaVR.dll> [game arguments]\n");return 2;}
    auto game=std::filesystem::absolute(argv[1]),dll=std::filesystem::absolute(argv[2]);
    std::filesystem::path hunter;bool hunterPanel=true,frameTrace=false;std::vector<std::wstring> gameArguments;
    for(int i=3;i<argc;++i){
        if(!wcscmp(argv[i],L"--shader-hunter")||!wcscmp(argv[i],L"--shader-filter")){
            hunterPanel=!wcscmp(argv[i],L"--shader-hunter");if(!hunter.empty()||i+1>=argc){fprintf(stderr,"Specify one shader hunter DLL.\n");return 13;}hunter=std::filesystem::absolute(argv[++i]);
        }else if(!wcscmp(argv[i],L"--frame-trace")){frameTrace=true;}else gameArguments.emplace_back(argv[i]);
    }
    if(!hunter.empty()&&(!std::filesystem::is_regular_file(hunter)||_wcsicmp(hunter.filename().c_str(),L"SyberiaShaderHunter.dll"))){fprintf(stderr,"Shader hunter DLL missing or has an unexpected name.\n");return 13;}
    if(!std::filesystem::is_regular_file(game)||!std::filesystem::is_regular_file(dll)){fprintf(stderr,"Game or mod file missing\n");return 3;}
    bool attach=argc==5&&!wcscmp(argv[3],L"--attach");
    bool audit=!_wcsicmp(dll.filename().c_str(),L"SyberiaVRAudit.dll");
    if(attach&&!audit){fprintf(stderr,"VR rendering requires a fresh DirectX 11 launch. Attach is reserved for the read-only inspector.\n");return 10;}
    if(frameTrace&&(attach||audit)){fprintf(stderr,"Frame timing requires a fresh native VR launch.\n");return 14;}
    if(!hunter.empty()&&(attach||audit)){fprintf(stderr,"Startup shader capture requires a fresh VR launch.\n");return 13;}
    if(!attach&&AlreadyRunning(game)){fprintf(stderr,"Syberia is already running. Save and close it normally before launching VR.\n");return 11;}
    if(!Supported(game.parent_path()))return 4;
    if(!audit&&!Probe(dll.parent_path()/L"SyberiaVR.present")){fprintf(stderr,"D3D11 launch probe failed\n");return 5;}
    if(!hunter.empty()){std::error_code error;std::filesystem::copy_file(dll.parent_path()/L"SyberiaVR.present",hunter.parent_path()/L"SyberiaShaderHunter.present",std::filesystem::copy_options::overwrite_existing,error);if(error){fprintf(stderr,"Cannot prepare shader hunter Present probe.\n");return 13;}}
    std::wstring command=L"\""+game.wstring()+L"\"";
    if(!audit)command+=L" -force-d3d11";
    for(const auto& argument:gameArguments){
        if(attach)break;
        if(!_wcsicmp(argument.c_str(),L"-force-d3d12")||!_wcsicmp(argument.c_str(),L"-force-vulkan")){fprintf(stderr,"This VR build requires DirectX 11.\n");return 12;}
        command+=L" \""+argument+L"\"";
    }
    STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION process{};
    if(attach){process.dwProcessId=wcstoul(argv[4],nullptr,10);process.hProcess=OpenProcess(PROCESS_CREATE_THREAD|PROCESS_QUERY_INFORMATION|PROCESS_VM_OPERATION|PROCESS_VM_READ|PROCESS_VM_WRITE|SYNCHRONIZE,FALSE,process.dwProcessId);if(!process.hProcess)return 8;
        wchar_t path[32768];DWORD length=32768;if(!QueryFullProcessImageNameW(process.hProcess,0,path,&length)||_wcsicmp(path,game.c_str())){fprintf(stderr,"Attach process path mismatch\n");CloseHandle(process.hProcess);return 9;}}
    else if(!CreateProcessW(game.c_str(),command.data(),nullptr,nullptr,FALSE,hunter.empty()?0:CREATE_SUSPENDED,nullptr,game.parent_path().c_str(),&startup,&process)){fprintf(stderr,"Game launch failed %lu\n",GetLastError());return 6;}
    std::ofstream(dll.parent_path()/L"SyberiaVR.pid")<<process.dwProcessId;
    printf("Syberia PID %lu\n",process.dwProcessId);fflush(stdout);
    bool hunterReady=false;
    if(!hunter.empty()){
        auto event=CreateEventW(nullptr,TRUE,FALSE,(L"Local\\SyberiaVR.ShaderHunter.Early."+std::to_wstring(process.dwProcessId)).c_str());
        hunterReady=event&&Inject(process.hProcess,hunter)&&WaitForSingleObject(event,15000)==WAIT_OBJECT_0;
        if(event)CloseHandle(event);
        ResumeThread(process.hThread);
        printf("Startup shader capture ready=%d; game main thread resumed.\n",hunterReady);fflush(stdout);
        if(!hunterReady)fprintf(stderr,"Startup capture could not initialize. Continuing the game normally; existing shader IDs may be session-only.\n");
    }
    bool ready=false;for(int attempt=0;attempt<600&&!ready;++attempt){
        if(WaitForSingleObject(process.hProcess,0)==WAIT_OBJECT_0)break;
        auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,process.dwProcessId);
        if(snapshot!=INVALID_HANDLE_VALUE){MODULEENTRY32W module{sizeof(module)};if(Module32FirstW(snapshot,&module))do{if(!_wcsicmp(module.szModule,L"GameAssembly.dll"))ready=true;}while(!ready&&Module32NextW(snapshot,&module));CloseHandle(snapshot);}if(!ready)Sleep(100);
    }
    if(ready&&!attach){WaitForInputIdle(process.hProcess,15000);printf("Waiting for native game startup before loading graphics-linked VR code.\n");fflush(stdout);Sleep(25000);}
    bool loaded=ready&&Inject(process.hProcess,dll);printf("Mod loaded=%d\n",loaded);fflush(stdout);
    if(loaded&&frameTrace){
        wchar_t own[32768]{};GetModuleFileNameW(nullptr,own,_countof(own));auto folder=dll.parent_path()/L"frame-traces"/(L"PID-"+std::to_wstring(process.dwProcessId));
        std::wstring traceCommand=L"\""+std::wstring(own)+L"\" --trace-collect "+std::to_wstring(process.dwProcessId)+L" \""+folder.wstring()+L"\"";std::vector<wchar_t> traceArgs(traceCommand.begin(),traceCommand.end());traceArgs.push_back(0);
        STARTUPINFOW traceStartup{sizeof(traceStartup)};traceStartup.dwFlags=STARTF_USESHOWWINDOW;traceStartup.wShowWindow=SW_HIDE;PROCESS_INFORMATION traceProcess{};
        if(CreateProcessW(own,traceArgs.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW|BELOW_NORMAL_PRIORITY_CLASS,nullptr,dll.parent_path().c_str(),&traceStartup,&traceProcess)){CloseHandle(traceProcess.hThread);CloseHandle(traceProcess.hProcess);wprintf(L"Bounded frame timing collector: %ls\n",folder.c_str());}else fprintf(stderr,"Frame collector could not start (%lu); game continues.\n",GetLastError());
    }
    if(loaded&&hunterReady&&hunterPanel){
        auto controller=hunter.parent_path()/L"SyberiaShaderHunterControl.exe";std::wstring args=L"\""+controller.wstring()+L"\" "+std::to_wstring(process.dwProcessId);STARTUPINFOW controlStartup{sizeof(controlStartup)};controlStartup.dwFlags=STARTF_USESHOWWINDOW;controlStartup.wShowWindow=SW_SHOWNOACTIVATE;PROCESS_INFORMATION controls{};
        if(CreateProcessW(controller.c_str(),args.data(),nullptr,nullptr,FALSE,0,nullptr,hunter.parent_path().c_str(),&controlStartup,&controls)){CloseHandle(controls.hThread);CloseHandle(controls.hProcess);}else fprintf(stderr,"Could not open shader hunter controls; run its attach launcher once gameplay is ready.\n");
    }
    if(loaded&&!attach){printf("Keeping the game session alive. Close Syberia normally when finished.\n");fflush(stdout);WaitForSingleObject(process.hProcess,INFINITE);DWORD exitCode{};GetExitCodeProcess(process.hProcess,&exitCode);printf("Syberia exit code=%lu\n",exitCode);}
    if(process.hThread)CloseHandle(process.hThread);CloseHandle(process.hProcess);return loaded?0:7;
}
