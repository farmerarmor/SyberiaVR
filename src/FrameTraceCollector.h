#pragma once
#include "FrameTrace.h"
#include <windows.h>
#include <filesystem>
#include <cstdio>
#include <share.h>
namespace frametrace {
// Only this separate helper performs CSV I/O. Two rotating 8 MiB files bound disk use.
class Csv {
    std::filesystem::path folder;FILE* output{};unsigned index{};uint64_t bytes{},limit;
public:
    explicit Csv(std::filesystem::path path,uint64_t byteLimit=8*1024*1024):folder(std::move(path)),limit(byteLimit){}
    ~Csv(){if(output)fclose(output);}
    bool Open(){
        if(output)fclose(output);output=nullptr;std::error_code error;std::filesystem::create_directories(folder,error);if(error)return false;
        output=_wfsopen((folder/(L"frames-"+std::to_wstring(index)+L".csv")).c_str(),L"w",_SH_DENYNO);if(!output)return false;
        bytes=fprintf(output,"sequence,qpc_frequency,wall_filetime_100ns,reader_lost,producer_skipped");for(auto name:Columns)bytes+=fprintf(output,",%s",name);bytes+=fprintf(output,"\n");return true;
    }
    bool Append(uint64_t sequence,const Shared& header,const Sample& sample,uint64_t lost){
        if(!output&&!Open())return false;
        if(bytes>=limit){index^=1;if(!Open())return false;}
        auto qpc=sample.desktopReturn?sample.desktopReturn:sample.submitReturn;
        auto offset=(qpc-(int64_t)header.qpcBase)*10000000.0/header.frequency;
        auto filetime=(int64_t)header.filetimeBase+(int64_t)offset;
        auto count=fprintf(output,"%llu,%llu,%lld,%llu,%llu",sequence,header.frequency,filetime,lost,header.skipped.load());if(count<0)return false;bytes+=count;
        for(auto word:std::bit_cast<std::array<int64_t,Columns.size()>>(sample)){count=fprintf(output,",%lld",word);if(count<0)return false;bytes+=count;}bytes+=fprintf(output,"\n");return !ferror(output);
    }
    void Flush(){if(output)fflush(output);}
};
inline int Collect(uint32_t pid,const std::filesystem::path& output,const wchar_t* expectedExecutable=L"SyberiaHD.exe"){
    auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);if(!process)return 2;
    wchar_t executable[32768]{};DWORD length=_countof(executable);
    if(!QueryFullProcessImageNameW(process,0,executable,&length)||_wcsicmp(std::filesystem::path(executable).filename().c_str(),expectedExecutable)){CloseHandle(process);return 3;}
    auto owner=CreateMutexW(nullptr,FALSE,(Name(pid)+L".Collector").c_str());
    struct Owner {HANDLE value;~Owner(){if(value)CloseHandle(value);}} ownerScope{owner};
    if(!owner||GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(process);return 6;}
    std::error_code directoryError;std::filesystem::create_directories(output,directoryError);
    auto status=[&](const char* message){auto file=_wfsopen((output/L"collector-status.txt").c_str(),L"w",_SH_DENYNO);if(file){fprintf(file,"%s\n",message);fclose(file);}};
    status("Waiting for native trace mapping; game remains in control.");
    HANDLE mapping{};Shared* shared{};
    while(WaitForSingleObject(process,0)==WAIT_TIMEOUT){
        mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,Name(pid).c_str());
        if(mapping){shared=(Shared*)MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Shared));if(Compatible(shared,pid))break;if(shared)UnmapViewOfFile(shared);shared=nullptr;CloseHandle(mapping);mapping=nullptr;}
        WaitForSingleObject(process,100);
    }
    if(!shared){status("Game exited before trace mapping became available.");CloseHandle(process);return 4;}
    status("Collecting per-frame CPU records. Two 8 MiB CSV files rotate; no GPU or compositor counters are inferred.");
    Csv csv(output);uint64_t next=1,lost{},lastFlush{};bool ok=true,exited=false;
    for(;;){
        auto head=shared->head.load(std::memory_order_acquire);
        if(head>=next&&head-next>=Capacity){auto first=head-Capacity+1;lost+=first-next;next=first;}
        while(next<=head){Sample sample{};auto result=Read(*shared,next,sample);if(result==ReadResult::Busy)break;
            if(result==ReadResult::Present)ok=csv.Append(next,*shared,sample,lost);else ++lost;++next;if(!ok)break;}
        auto now=GetTickCount64();if(now-lastFlush>=1000){csv.Flush();lastFlush=now;}
        if(!ok||exited)break;exited=WaitForSingleObject(process,50)!=WAIT_TIMEOUT;
    }
    status(ok?"Collector ended with game; CSV files retained.":"CSV write failed; game rendering was not blocked.");csv.Flush();UnmapViewOfFile(shared);CloseHandle(mapping);CloseHandle(process);return ok?0:5;
}
}
