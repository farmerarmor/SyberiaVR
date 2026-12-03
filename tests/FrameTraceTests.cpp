#include "FrameTraceCollector.h"
#include "HdrpTiming.h"
#include "IncrementalGcPressure.h"
#include <cassert>
#include <thread>
#include <memory>
#include <fstream>
#include <cstdio>
#include <vector>
#include <new>

namespace {
uint64_t testGcSlice = 3'000'000;
bool testGcIncremental = true;
unsigned testGcWrites{};

void CheckGcSlice() {
    const incrementalgc::Api api{
        [] { return testGcIncremental; },
        [] { return testGcSlice; },
        [](uint64_t value) { ++testGcWrites; testGcSlice = value; }
    };
    {
        incrementalgc::Scope limited(api, 1'500'000);
        assert(limited.AppliedNanoseconds() == 1'500'000 && testGcSlice == 1'500'000);
        incrementalgc::Scope nested(api, 2'000'000);
        assert(nested.AppliedNanoseconds() == 0 && testGcWrites == 1);
    }
    assert(testGcSlice == 3'000'000 && testGcWrites == 2);
    {
        incrementalgc::Scope limited(api, 1'500'000);
        testGcSlice = 2'500'000;
    }
    assert(testGcSlice == 2'500'000 && testGcWrites == 3);

    using incrementalgc::BeforeWaitBudgetNs;
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 6'900'000, 4'100'000) == 1'200'000);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 6'900'000, 7'900'000) == 216'667);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 6'900'000, 10'900'000) == 0);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 1'000'000, 4'100'000) == 0);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 18'000'000, 4'100'000) == 0);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 6'900'000, -1) == 0);
    assert(BeforeWaitBudgetNs(1'200'000, 0, 6'900'000, 4'100'000) == 0);
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 6'900'000, 4'900'000, true) == 3'000'000);
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 6'900'000, 10'900'000, true) == 0);
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 18'000'000, 4'100'000, true) == 0);
    // Stage32's factory-mill trace normally leaves about 5.25 ms before the wait returns.
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 5'250'000, 5'600'000, true) == 2'250'000);
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 5'250'000, 5'600'000, true, 2'000'000) == 3'000'000);
    assert(BeforeWaitBudgetNs(3'000'000, 11'111'111, 5'250'000, 9'400'000, true, 2'000'000) == 0);
    assert(BeforeWaitBudgetNs(3'000'000, 16'666'667, 5'250'000, 5'600'000, true, 2'000'000) == 2'472'223);
    assert(BeforeWaitBudgetNs(1'200'000, 11'111'111, 6'900'000, 7'900'000, false, 1'000'000) == 216'667);
    using incrementalgc::MeasuredBeforeWaitBudgetNs;
    assert(MeasuredBeforeWaitBudgetNs(3'000'000, 11'111'111, 7'900'000) == 2'911'111);
    assert(MeasuredBeforeWaitBudgetNs(3'000'000, 11'111'111, 5'900'000) == 3'000'000);
    assert(MeasuredBeforeWaitBudgetNs(3'000'000, 11'111'111, 11'000'000) == 0);
    assert(MeasuredBeforeWaitBudgetNs(3'000'000, 11'111'111, -1) == 0);
    testGcIncremental = false;
    {
        incrementalgc::Scope inactive(api, 1'500'000);
        assert(inactive.AppliedNanoseconds() == 0);
    }
    assert(testGcSlice == 2'500'000 && testGcWrites == 3);
}

void CheckGcPressure() {
    using namespace incrementalgc;
    assert(AdjustedAllocationBytes(800, 10, 40, 20, 5, 64, 60) == 791);
    assert(AdjustedAllocationBytes(800, 99, 0, 0, 5, 60, 60) == 805);
    assert(AdjustedAllocationBytes(800, 0, 900, 0, 0, 0, 0) == 100);
    assert(Pressure{}.Choose(0) == Work::None);
    const Pressure belowWindow{11, 10'000'000, 13'500'000, false};
    const Pressure withinWindow{11, 12'100'000, 13'500'000, false};
    const Pressure due{11, 13'500'000, 13'500'000, false};
    const Pressure marking{11, 0, 0, true};
    const Pressure smallThreshold{11, 600, 800, false};
    assert(belowWindow.Choose(0) == Work::None && smallThreshold.Choose(0) == Work::None);
    assert(withinWindow.Choose(0) == Work::StartEarly && withinWindow.Choose(11) == Work::None);
    assert(due.Choose(11) == Work::Step && marking.Choose(11) == Work::Step);
    const RecentCollection observed{1'800'000, 1000, 11};
    assert(observed.Fits(2'000'000, 1500));
    assert(!observed.Fits(1'999'999, 1500) && !observed.Fits(2'000'000, 2501));
    assert(!RecentCollection{}.Fits(2'000'000, 1500));
    const RecentCollection quick{1'100'000, 1000, 11};
    assert(!quick.Fits(1'400'000, 1500) && quick.Fits(1'500'000, 1500));

    PartialPauseHistory pauses;
    pauses.Record(2'600'000, 1000);
    pauses.Record(2'700'000, 1200);
    assert(!pauses.Fits(3'000'000, 1200));
    pauses.Record(4'000'000, 1400);
    assert(pauses.Fits(2'700'000, 1500) && !pauses.Fits(2'699'999, 1500));
    assert(!pauses.Fits(3'000'000, 3001));

    Pressure nearMeasured{11, 10'600'000, 13'500'000, false, true};
    assert(nearMeasured.Choose(0) == Work::None && nearMeasured.CanStartMeasured(0));
    assert(!nearMeasured.CanStartMeasured(11));
    nearMeasured.partialStart = false;
    assert(!nearMeasured.CanStartMeasured(0));
    nearMeasured.periodicFullStart = true;
    assert(nearMeasured.CanStartPeriodicFull(0) && !nearMeasured.CanStartMeasured(0));
    assert(!nearMeasured.CanStartPeriodicFull(11));
    nearMeasured.stepDue = true;
    assert(!nearMeasured.CanStartPeriodicFull(0));
    assert(!(Pressure{11, 599, 800, false, true}).CanStartMeasured(0));
    assert((Pressure{11, 600, 800, false, true}).CanStartMeasured(0));
    assert(FullMarkBudgetNs(1'999'999) == 0);
    assert(FullMarkBudgetNs(2'000'000) == 1'200'000);
    assert(FullMarkBudgetNs(2'800'000) == 2'000'000);
}
}

void CheckHdrpTiming() {
    using namespace hdrptiming;
    frametrace::HdrpProfile result{};
    Accounting timing(result);
    const auto outside = timing.Enter(Phase::Request, 100);
    const auto request = timing.Enter(Phase::GraphExecute, 110);
    const auto execute = timing.Enter(Phase::UnitySubmit, 130);
    timing.Leave(execute, 135);
    timing.Leave(request, 145);
    timing.Leave(outside, 160);
    assert(outside == Phase::Count && request == Phase::Request && execute == Phase::GraphExecute);
    assert(result.phases[static_cast<size_t>(Phase::Request)].ticks == 25);
    assert(result.phases[static_cast<size_t>(Phase::GraphExecute)].ticks == 30);
    assert(result.phases[static_cast<size_t>(Phase::UnitySubmit)].ticks == 5);

    bindings = Bit(Phase::Cull);
    frametrace::HdrpProfile enabled{}, disabled{};
    {
        FrameScope frame(enabled, true);
        PhaseScope cull(Phase::Cull);
        std::thread unrelated([] {
            assert(!active);
            PhaseScope ignored(Phase::Cull);
        });
        unrelated.join();
    }
    assert(!active && enabled.bindingMask == Bit(Phase::Cull));
    assert(enabled.phases[static_cast<size_t>(Phase::Cull)].calls == 1);
    {
        FrameScope frame(disabled, false);
        PhaseScope ignored(Phase::Cull);
    }
    assert(!active && disabled.bindingMask == 0 && disabled.phases[0].calls == 0);
    bindings = 0;
}

int wmain(int argc,wchar_t** argv){
    if(argc==2&&!wcscmp(argv[1],L"--producer")){
        auto mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(frametrace::Shared),frametrace::Name(GetCurrentProcessId()).c_str());assert(mapping);
        auto shared=(frametrace::Shared*)MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(frametrace::Shared));assert(shared);new(shared)frametrace::Shared{};
        LARGE_INTEGER frequency{},qpc{};QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&qpc);FILETIME time{};GetSystemTimePreciseAsFileTime(&time);
        shared->pid=GetCurrentProcessId();shared->frequency=frequency.QuadPart;shared->qpcBase=qpc.QuadPart;shared->filetimeBase=(uint64_t(time.dwHighDateTime)<<32)|time.dwLowDateTime;shared->ready=1;
        for (unsigned i = 1; i <= 20; ++i) {
            frametrace::Sample sample{};
            sample.pair = i;
            sample.unityFrame = i + 100;
            sample.flags = (5ull << 32) | 7;
            sample.xrPeriod = 11111111;
            QueryPerformanceCounter(&qpc);
            sample.desktopReturn = qpc.QuadPart;
            const auto millisecond = frequency.QuadPart / 1000;
            const auto cullTicks = (i == 10 ? 6 : 1) * millisecond;
            sample.main.nativeBegin = qpc.QuadPart - cullTicks - millisecond;
            sample.main.nativeReturn = qpc.QuadPart;
            sample.main.hdrp.bindingMask = hdrptiming::Bit(hdrptiming::Phase::Cull);
            sample.main.hdrp.phases[0] = {cullTicks, 2};
            sample.main.hdrpGcTimeSliceNs = i <= 10 ? 1'500'000 : 0;
            sample.beforeWaitGcEnabled = i > 10;
            sample.beforeWaitGcBudgetNs = i > 10 ? 1'200'000 : 0;
            sample.beforeWaitGcTicks = i > 10 ? millisecond : 0;
            assert(frametrace::Write(*shared, sample));
            Sleep(5);
        }
        Sleep(150);
        UnmapViewOfFile(shared);CloseHandle(mapping);return 0;
    }
    CheckHdrpTiming();
    CheckGcSlice();
    CheckGcPressure();
    using namespace frametrace;Ring<8> small;Sample sample{};sample.pair=1;sample.main.renderEntry=17;
    sample.main.hdrp.bindingMask=hdrptiming::Bit(HdrpPhase::Cull);
    sample.main.hdrp.phases[0]={100,2};
    assert(Write(small,sample));Sample out{};assert(Read(small,1,out)==ReadResult::Present&&out.pair==1&&out.main.renderEntry==17);
    assert(out.main.hdrp.bindingMask==1&&out.main.hdrp.phases[0].ticks==100&&out.main.hdrp.phases[0].calls==2);
    small.slots[1].owner=1;sample.pair=2;assert(!Write(small,sample)&&small.head==2&&small.skipped==1);small.slots[1].owner=0;
    assert(Read(small,2,out)==ReadResult::Missing);
    for(unsigned i=3;i<40;++i){sample.pair=i;assert(Write(small,sample));}assert(Read(small,1,out)==ReadResult::Missing);assert(Read(small,39,out)==ReadResult::Present&&out.pair==39);
    Ring<64> concurrent;std::atomic<bool> done{};std::thread writer([&]{for(uint64_t i=1;i<=100000;++i){Sample s{};s.pair=i;s.unityFrame=i^0xa5a5;s.main.renderEntry=(int64_t)i+9;Write(concurrent,s);}done=true;});
    uint64_t next=1,checked{};while(!done||next<=concurrent.head.load()){auto head=concurrent.head.load();if(head>=next&&head-next>=64)next=head-63;if(next>head){std::this_thread::yield();continue;}auto result=Read(concurrent,next,out);if(result==ReadResult::Busy)continue;if(result==ReadResult::Present){assert(out.pair==next&&out.unityFrame==(next^0xa5a5)&&out.main.renderEntry==(int64_t)next+9);++checked;}++next;}writer.join();assert(checked>0);
    auto header=std::make_unique<Shared>();header->pid=GetCurrentProcessId();header->frequency=10000000;header->qpcBase=100;header->filetimeBase=1000000;header->ready=1;assert(Compatible(header.get(),GetCurrentProcessId()));
    header->version++;assert(!Compatible(header.get(),GetCurrentProcessId()));header->version--;
    auto folder=std::filesystem::current_path()/L"trace-fixture";{Csv csv(folder,1800);for(unsigned i=1;i<=20;++i){Sample s{};s.pair=i;s.desktopReturn=100+i;assert(csv.Append(i,*header,s,0));}csv.Flush();}
    unsigned files{};for(auto& file:std::filesystem::directory_iterator(folder)){++files;assert(file.file_size()<2500);std::ifstream input(file.path());std::string line;std::getline(input,line);assert(line.starts_with("sequence,qpc_frequency,wall_filetime_100ns"));assert(line.find("graphics_callback_qpc")!=std::string::npos);}assert(files==2);
    // Run the production collector against an owned stand-in process, never a game.
    wchar_t own[32768]{};GetModuleFileNameW(nullptr,own,_countof(own));std::wstring command=L"\""+std::wstring(own)+L"\" --producer";std::vector<wchar_t> args(command.begin(),command.end());args.push_back(0);STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION child{};
    assert(CreateProcessW(own,args.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child));
    auto processFolder=std::filesystem::current_path()/L"trace-process-fixture";
    assert(Collect(GetCurrentProcessId(),processFolder)==3);
    assert(Collect(child.dwProcessId,processFolder,std::filesystem::path(own).filename().c_str())==0);
    assert(WaitForSingleObject(child.hProcess,5000)==WAIT_OBJECT_0);DWORD code{};assert(GetExitCodeProcess(child.hProcess,&code)&&code==0);CloseHandle(child.hThread);CloseHandle(child.hProcess);
    std::ifstream captured(processFolder/L"frames-0.csv");std::string line;unsigned rows{};std::getline(captured,line);while(std::getline(captured,line))if(!line.empty())++rows;assert(rows==20);
    puts("Production collector lifecycle: owned child, all 20 records retained including exit drain; process guard defaults to Syberia only.");
    puts("Trace IPC: complete concurrent records, overwrite detection and busy-slot drop without waiting; version guards and bounded two-file CSV rotation passed.");
}
