// Exercise the production Present/Begin path with real WARP textures and a
// deterministic in-process XR runtime. No headset, game or injection is used.
#define xrWaitFrame FixtureWaitFrame
#define xrBeginFrame FixtureBeginFrame
#define xrLocateViews FixtureLocateViews
#define xrAcquireSwapchainImage FixtureAcquire
#define xrWaitSwapchainImage FixtureWaitImage
#define xrReleaseSwapchainImage FixtureRelease
#define xrEndFrame FixtureEndFrame
#include "../src/OpenXRBridge.cpp"
#include <cassert>
#include <cstdio>
#include <memory>
namespace {
ComPtr<IDXGISwapChain> fixtureSwap;
ComPtr<ID3D11Texture2D> fixtureLeft,fixtureRight,fixtureUI,fixtureEyeTargets[2],fixtureUITarget,fixtureMenuTarget;
unsigned acquired{},released{},ended{},nativePresents{};bool early{},complete{},withUI{},menuMode{},renderRequested=true;
bool delayedAcquire{},delayedDesktop{},delayedQueue{},conversionFails{};
bool checkSceneFlip{};
bool slowGc{};
incrementalgc::Work gcWork=incrementalgc::Work::Step;
unsigned gcCalls{};
uint64_t gcBudgetNs{};
unsigned measuredCalls{};
bool measuredDeclines{};
unsigned fullGcCalls{};
bool fullGcDeclines{};
XrTime displayTime=1'000'000'000;XrDuration displayPeriod=11'111'111;
constexpr uint32_t Red=0xff0000ff,Blue=0xffff0000,Green=0xff00ff00;
constexpr uint32_t LeftTop=0xb53482d6, RightTop=0xa6b95321;
uint32_t ReadPixel(ID3D11Texture2D* texture, unsigned row=0){
    D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=d.MiscFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;assert(SUCCEEDED(xr::device->CreateTexture2D(&d,nullptr,&copy)));xr::context->CopyResource(copy.Get(),texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};assert(SUCCEEDED(xr::context->Map(copy.Get(),0,D3D11_MAP_READ,0,&mapped)));auto value=*reinterpret_cast<const uint32_t*>(static_cast<const char*>(mapped.pData)+row*mapped.RowPitch);xr::context->Unmap(copy.Get(),0);return value;
}
uint32_t MonitorPixel(){ComPtr<ID3D11Texture2D> back;assert(SUCCEEDED(fixtureSwap->GetBuffer(0,IID_PPV_ARGS(&back))));return ReadPixel(back.Get());}
HRESULT STDMETHODCALLTYPE NativePresent(IDXGISwapChain* swap,UINT sync,UINT flags){
    if(delayedDesktop)Sleep(12);
    assert(swap==fixtureSwap.Get()&&sync==0&&flags==0);assert(ended==1);
    assert(WaitForSingleObject(xr::frameDone,0)==WAIT_OBJECT_0);
    auto actual=MonitorPixel();printf("monitor early=%d complete=%d ui=%d menu=%d actual=%08x expected=%08x mirrorFailure=%d\n",early,complete,withUI,menuMode,actual,(complete&&!menuMode?Red:Green),xr::mirrorFailed.load());fflush(stdout);assert(actual==(complete&&!menuMode?Red:Green));++nativePresents;return S_OK;
}
incrementalgc::Work CollectFixture(uint64_t budgetNs) {
    assert(WaitForSingleObject(xr::frameDone,0)==WAIT_OBJECT_0);
    ++gcCalls;
    gcBudgetNs=budgetNs;
    if(slowGc)Sleep(12);
    return gcWork;
}
incrementalgc::Work MeasuredFixture(uint64_t budgetNs) {
    assert(WaitForSingleObject(xr::frameDone,0)==WAIT_OBJECT_0);
    assert(budgetNs > 0 && budgetNs <= 3'000'000);
    ++measuredCalls;
    return measuredDeclines ? incrementalgc::Work::None : incrementalgc::Work::MeasuredEarly;
}
incrementalgc::Work FullCollectionFixture(uint64_t budgetNs) {
    assert(WaitForSingleObject(xr::frameDone, 0) == WAIT_OBJECT_0);
    assert(budgetNs > 0 && budgetNs <= incrementalgc::MaximumFullStartBudgetNs);
    ++fullGcCalls;
    return fullGcDeclines ? incrementalgc::Work::None : incrementalgc::Work::PeriodicFull;
}
}
XRAPI_ATTR XrResult XRAPI_CALL FixtureWaitFrame(XrSession,const XrFrameWaitInfo*,XrFrameState* output){
    output->predictedDisplayTime=displayTime;output->predictedDisplayPeriod=displayPeriod;output->shouldRender=renderRequested?XR_TRUE:XR_FALSE;return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL FixtureBeginFrame(XrSession,const XrFrameBeginInfo*){return XR_SUCCESS;}
XRAPI_ATTR XrResult XRAPI_CALL FixtureLocateViews(XrSession,const XrViewLocateInfo* info,XrViewState* state,uint32_t capacity,uint32_t* count,XrView* views){
    assert(info->displayTime==displayTime&&capacity==2);*count=2;state->viewStateFlags=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
    for(unsigned eye=0;eye<2;++eye){views[eye].pose.orientation.w=1;views[eye].pose.position.x=eye?.032f:-.032f;views[eye].fov={-.7f,.8f,.75f,-.6f};}return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL FixtureAcquire(XrSwapchain chain,const XrSwapchainImageAcquireInfo*,uint32_t* index){
    assert(chain&&reinterpret_cast<uintptr_t>(chain)<=4);*index=0;++acquired;return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL FixtureWaitImage(XrSwapchain,const XrSwapchainImageWaitInfo*){if(delayedAcquire&&acquired==1)Sleep(12);return XR_SUCCESS;}
XRAPI_ATTR XrResult XRAPI_CALL FixtureConvertTime(XrInstance,XrTime time,LARGE_INTEGER* output){if(conversionFails)return XR_ERROR_TIME_INVALID;output->QuadPart=time/100;return XR_SUCCESS;}
XRAPI_ATTR XrResult XRAPI_CALL FixtureRelease(XrSwapchain,const XrSwapchainImageReleaseInfo*){++released;return XR_SUCCESS;}
XRAPI_ATTR XrResult XRAPI_CALL FixtureEndFrame(XrSession,const XrFrameEndInfo* info){
    assert(info->displayTime==displayTime);assert(WaitForSingleObject(xr::frameDone,0)==WAIT_TIMEOUT);
    auto leases=menuMode?1u:complete?(withUI?3u:2u):0u;assert(acquired==leases&&released==leases);
    auto layers=menuMode?1u:complete?(withUI?2u:1u):0u;assert(info->layerCount==layers);
    if(complete&&!menuMode){
        auto projection=(const XrCompositionLayerProjection*)info->layers[0];assert(projection->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION&&projection->viewCount==2);
        assert(projection->views[0].pose.position.x==-.032f&&projection->views[1].pose.position.x==.032f);
        for (int eye=0;eye<2;++eye) {
            const auto& view = projection->views[eye];
            assert(view.fov.angleLeft==-.7f && view.fov.angleRight==.8f);
            assert(view.fov.angleUp==.75f && view.fov.angleDown==-.6f);
            assert(view.subImage.swapchain==xr::chains[eye] && view.subImage.imageRect.extent.width==2 && view.subImage.imageRect.extent.height==2);
            const auto rawTop = eye==0?LeftTop:RightTop;
            const auto rawBottom = eye==0?Red:Blue;
            assert(ReadPixel(fixtureEyeTargets[eye].Get())==rawBottom);
            if (checkSceneFlip) assert(ReadPixel(fixtureEyeTargets[eye].Get(),1)==rawTop);
        }
        if(withUI){assert(info->layers[1]->type==XR_TYPE_COMPOSITION_LAYER_QUAD);assert(ReadPixel(fixtureUITarget.Get())==0);}
    }
    if(menuMode){assert(info->layers[0]->type==XR_TYPE_COMPOSITION_LAYER_QUAD);assert(ReadPixel(fixtureMenuTarget.Get())==Green);}
    assert(MonitorPixel()==(!early&&complete&&!menuMode?Red:Green));++ended;return XR_SUCCESS;
}
int main(){
    modulePath=std::filesystem::current_path()/L"BridgePacingFixture.dll";
    D3D_FEATURE_LEVEL feature{};assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&xr::device,&feature,&xr::context)));
    auto window=CreateWindowExW(0,L"STATIC",L"SyberiaVR pacing fixture",WS_OVERLAPPED,0,0,16,16,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);assert(window);
    ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIFactory> factory;assert(SUCCEEDED(xr::device.As(&dxgi))&&SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))));
    DXGI_SWAP_CHAIN_DESC sd{};sd.BufferDesc.Width=sd.BufferDesc.Height=2;sd.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=1;sd.OutputWindow=window;sd.Windowed=TRUE;sd.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;assert(SUCCEEDED(factory->CreateSwapChain(xr::device.Get(),&sd,&fixtureSwap)));
    auto texture=[](uint32_t top,uint32_t bottom,DXGI_FORMAT format=DXGI_FORMAT_R8G8B8A8_TYPELESS){D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=2;d.MipLevels=d.ArraySize=1;d.Format=format;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;uint32_t values[]={top,top,bottom,bottom};D3D11_SUBRESOURCE_DATA init{values,8,0};ComPtr<ID3D11Texture2D> out;assert(SUCCEEDED(xr::device->CreateTexture2D(&d,&init,&out)));return out;};
    fixtureLeft=texture(Red,Red);fixtureRight=texture(Blue,Blue);fixtureUI=texture(0,0);fixtureUITarget=texture(0,0);fixtureMenuTarget=texture(0,0);
    xr::sceneFormat=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    for(unsigned eye=0;eye<2;++eye){fixtureEyeTargets[eye]=texture(0,0,xr::sceneFormat);xr::chains[eye]=reinterpret_cast<XrSwapchain>(uintptr_t(eye+1));xr::images[eye].push_back({XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR,nullptr,fixtureEyeTargets[eye].Get()});}
    xr::uiChain=reinterpret_cast<XrSwapchain>(uintptr_t(3));xr::uiImages.push_back({XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR,nullptr,fixtureUITarget.Get()});xr::uiWidth=xr::uiHeight=2;
    xr::menuChain=reinterpret_cast<XrSwapchain>(uintptr_t(4));xr::menuImages.push_back({XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR,nullptr,fixtureMenuTarget.Get()});xr::menuWidth=xr::menuHeight=2;xr::menuFormat=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    xr::ready=true;xr::running=true;xr::width=xr::height=2;xr::originalPresent=NativePresent;xr::flipY=xr::uiFlip=false;
    uint64_t serial{},traceSequence{};auto trace=std::make_unique<frametrace::Shared>();LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);trace->pid=GetCurrentProcessId();trace->frequency=frequency.QuadPart;trace->ready=1;
    for(bool recording:{false,true})for(auto period:{XrDuration(11'111'111),XrDuration(22'222'222)})for(bool priority:{true,false})for(unsigned mode=0;mode<5;++mode){
        xr::traceEnabled=recording;xr::traceShared=recording?trace.get():nullptr;xr::convertTimeToQPC=recording?FixtureConvertTime:nullptr;
        bool delayedCase=recording&&priority&&period==11'111'111;
        delayedAcquire=delayedCase&&mode==0;delayedDesktop=delayedCase&&mode==1;delayedQueue=delayedCase&&mode==2;
        conversionFails=recording&&period==22'222'222&&mode==0;
        displayPeriod=period;renderRequested=mode!=4;
        early=priority;complete=mode!=2&&renderRequested;withUI=mode==1;menuMode=mode==3;xr::submitBeforeMirror=priority;xr::uiEnabled=withUI;xr::menu=menuMode;
        acquired=released=ended=nativePresents=0;displayTime+=displayPeriod;
        {ComPtr<ID3D11Texture2D> back;ComPtr<ID3D11RenderTargetView> view;assert(SUCCEEDED(fixtureSwap->GetBuffer(0,IID_PPV_ARGS(&back))));assert(SUCCEEDED(xr::device->CreateRenderTargetView(back.Get(),nullptr,&view)));float green[]={0,1,0,1};xr::context->ClearRenderTargetView(view.Get(),green);}
        xr::Frame frame{};frame.displayQpc=12345;frame.id=++serial;frame.unityFrame=serial+100;assert(xr::Begin(frame));assert(frame.time==displayTime&&frame.period==displayPeriod&&frame.readyTicks>0&&frame.eventWaitTicks>=0&&frame.runtimeWaitTicks>=0&&frame.render==renderRequested);
        assert(WaitForSingleObject(xr::frameDone,0)==WAIT_TIMEOUT);
        frametrace::Times phases{};phases.renderEntry=frame.beginQpc-2;phases.controlsDone=frame.beginQpc-1;phases.setupDone=frame.readyTicks;phases.bodyDone=frame.readyTicks;phases.nativeBegin=frame.readyTicks;phases.nativeReturn=frame.readyTicks;phases.scopeDone=frame.readyTicks;phases.uiDone=frame.readyTicks;phases.published=xr::ClockTicks();
        phases.hdrp.bindingMask=1;phases.hdrp.phases[0]={static_cast<int64_t>(frame.id),2};
        phases.hdrpGcTimeSliceNs=1'500'000;
        if(renderRequested){xr::Publish(fixtureLeft.Get(),fixtureRight.Get(),{frame.id,frame.unityFrame,complete?3u:1u},true,phases);if(delayedQueue)Sleep(12);xr::MarkRendered((uint32_t)frame.id);}
        if(withUI)xr::PublishUI(fixtureUI.Get(),frame.id,{});
        assert(SUCCEEDED(xr::Present(fixtureSwap.Get(),1,0)));assert(ended==1&&nativePresents==1&&!xr::frameOpen&&!xr::planOpen);if(!renderRequested)assert(xr::pacing.frames==0);
        if(recording){
            frametrace::Sample row{};assert(frametrace::Read(*trace,++traceSequence,row)==frametrace::ReadResult::Present);
            assert(row.pair==frame.id&&row.unityFrame==frame.unityFrame&&row.xrTime==displayTime&&row.xrPeriod==displayPeriod);
            assert(row.displayQpc==(conversionFails?0:displayTime/100));
            assert(row.submitReturn>=row.submitEnter&&row.submitEnter>=row.copiesDone&&row.desktopReturn>=row.desktopEnter&&row.frameDoneQpc>=row.submitReturn);
            assert(bool(row.flags&1)==(complete&&!menuMode));assert(bool(row.flags&2)==renderRequested);assert((row.flags&4)!=0);
            if(renderRequested){
                assert(row.main.renderEntry==phases.renderEntry&&row.main.published==phases.published&&row.graphicsMarker>=phases.published);
                assert(row.main.hdrp.bindingMask==1&&row.main.hdrp.phases[0].ticks==frame.id&&row.main.hdrp.phases[0].calls==2);
                assert(row.main.hdrpGcTimeSliceNs==1'500'000);
            }else assert(row.main.hdrp.bindingMask==0&&row.main.hdrp.phases[0].calls==0&&row.main.hdrpGcTimeSliceNs==0);
            if(delayedAcquire)assert(xr::TickMilliseconds(row.acquireTicks)>=10);
            if(delayedDesktop)assert(xr::TickMilliseconds(row.desktopReturn-row.desktopEnter)>=10);
            if(delayedQueue)assert(xr::TickMilliseconds(row.graphicsMarker-row.main.published)>=10);
        }else assert(trace->head.load()==0);

    }
    // Exercise the optional collection call at the real bridge boundary.
    xr::traceEnabled=true;
    xr::traceShared=trace.get();
    xr::convertTimeToQPC=FixtureConvertTime;
    conversionFails=false;
    delayedAcquire=delayedDesktop=delayedQueue=false;
    displayPeriod=11'111'111;
    early=complete=renderRequested=true;
    menuMode=withUI=false;
    xr::submitBeforeMirror=true;
    xr::menu=false;
    xr::uiEnabled=false;
    xr::state=XR_SESSION_STATE_FOCUSED;
    const auto stageFrame=[&](bool steady=true) {
        xr::pending={};
        xr::pending.render=true;
        xr::pending.period=displayPeriod;
        xr::pending.steadyWait=steady;
        xr::pending.readyTicks=xr::ClockTicks()-xr::ClockFrequency()*4/1000;
        xr::pending.runtimeWaitTicks=xr::ClockFrequency()*7/1000;
        acquired=released=ended=nativePresents=0;
        displayTime+=displayPeriod;
    };
    const auto runGcFrame=[&](xr::BeforeWaitGc collection) {
        xr::Frame frame{};
        frame.id=++serial;
        frame.unityFrame=serial+100;
        assert(xr::Begin(frame,collection));
        assert(frame.time==displayTime&&frame.render);
        for (auto& view : frame.views) assert(view.fov.angleUp==.75f && view.fov.angleDown==-.6f);
        {ComPtr<ID3D11Texture2D> back;ComPtr<ID3D11RenderTargetView> view;assert(SUCCEEDED(fixtureSwap->GetBuffer(0,IID_PPV_ARGS(&back))));assert(SUCCEEDED(xr::device->CreateRenderTargetView(back.Get(),nullptr,&view)));float green[]={0,1,0,1};xr::context->ClearRenderTargetView(view.Get(),green);}
        xr::Publish(fixtureLeft.Get(),fixtureRight.Get(),{frame.id,frame.unityFrame,3},true);
        if(withUI) xr::PublishUI(fixtureUI.Get(),frame.id,{});
        xr::MarkRendered(static_cast<uint32_t>(frame.id));
        assert(SUCCEEDED(xr::Present(fixtureSwap.Get(),1,0)));
        frametrace::Sample row{};
        assert(frametrace::Read(*trace,++traceSequence,row)==frametrace::ReadResult::Present);
        assert(row.pair==frame.id&&row.xrTime==displayTime);
        assert(row.beforeWaitGcEnabled==static_cast<uint64_t>(frame.beforeWaitGcEnabled));
        assert(row.beforeWaitGcBudgetNs==frame.beforeWaitGcBudgetNs);
        assert(row.beforeWaitGcTicks==frame.beforeWaitGcTicks);
        assert(row.beforeWaitGcWork==static_cast<uint64_t>(frame.beforeWaitGcWork));
        return frame;
    };
    const xr::BeforeWaitGc gc{1'200'000,CollectFixture};
    stageFrame(false);
    assert(runGcFrame(gc).beforeWaitGcBudgetNs==0&&gcCalls==0);
    stageFrame();
    assert(runGcFrame({}).beforeWaitGcBudgetNs==0&&gcCalls==0);
    stageFrame();
    xr::state=XR_SESSION_STATE_VISIBLE;
    assert(runGcFrame(gc).beforeWaitGcBudgetNs==0&&gcCalls==0);
    stageFrame();
    xr::state=XR_SESSION_STATE_FOCUSED;
    slowGc=true;
    assert(xr::TickMilliseconds(runGcFrame(gc).beforeWaitGcTicks)>=10&&gcCalls==1&&gcBudgetNs==1'200'000);
    stageFrame();
    slowGc=false;
    assert(runGcFrame(gc).beforeWaitGcBudgetNs==0&&gcCalls==1);

    xr::nextBeforeWaitGcQpc=0;
    const xr::BeforeWaitGc earlyGc{3'000'000,CollectFixture,true};
    stageFrame();
    xr::pending.runtimeWaitTicks=xr::ClockFrequency()*4/1000;
    xr::pending.beforeWaitGcTicks=xr::ClockFrequency()*3/1000;
    gcWork=incrementalgc::Work::StartEarly;
    const auto started=runGcFrame(earlyGc);
    assert(started.beforeWaitGcWork==gcWork&&started.beforeWaitGcBudgetNs==3'000'000&&gcCalls==2);
    stageFrame();
    gcWork=incrementalgc::Work::None;
    const auto skipped=runGcFrame(earlyGc);
    assert(skipped.beforeWaitGcEnabled&&skipped.beforeWaitGcWork==gcWork&&skipped.beforeWaitGcBudgetNs==0&&gcCalls==3);
    const xr::BeforeWaitGc shortWaitGc{3'000'000,CollectFixture,true,2'000'000};
    stageFrame();
    xr::pending.runtimeWaitTicks=xr::ClockFrequency()*53/10000;
    gcWork=incrementalgc::Work::StartEarly;
    const auto shorterWait=runGcFrame(shortWaitGc);
    assert(shorterWait.beforeWaitGcWork==gcWork&&shorterWait.beforeWaitGcBudgetNs==3'000'000&&gcCalls==4);
    stageFrame();
    xr::pending.readyTicks=xr::ClockTicks()-xr::ClockFrequency()*10/1000;
    assert(runGcFrame(shortWaitGc).beforeWaitGcBudgetNs==0&&gcCalls==4);

    const xr::BeforeWaitGc measuredGc{3'000'000, CollectFixture, true, 2'000'000, MeasuredFixture};
    stageFrame(false);
    xr::pending.stableCadence=true;
    xr::pending.runtimeWaitTicks=xr::ClockFrequency()*29/10000;
    xr::pending.readyTicks=xr::ClockTicks()-xr::ClockFrequency()*8/1000;
    const auto scheduled=runGcFrame(measuredGc);
    assert(scheduled.beforeWaitGcWork==incrementalgc::Work::MeasuredEarly && measuredCalls==1 && gcCalls==4);
    assert(scheduled.beforeWaitGcBudgetNs>1'500'000 && scheduled.beforeWaitGcBudgetNs<3'000'000);
    stageFrame(false);
    assert(runGcFrame(measuredGc).beforeWaitGcBudgetNs==0 && measuredCalls==1 && gcCalls==4);
    stageFrame();
    xr::pending.stableCadence=true;
    measuredDeclines=true;
    assert(runGcFrame(measuredGc).beforeWaitGcWork==incrementalgc::Work::StartEarly && measuredCalls==2 && gcCalls==5);

    const xr::BeforeWaitGc periodicGc{3'000'000, CollectFixture, true, 2'000'000, MeasuredFixture, FullCollectionFixture};
    stageFrame(false);
    assert(runGcFrame(periodicGc).beforeWaitGcBudgetNs == 0 && fullGcCalls == 0);
    stageFrame();
    xr::pending.stableCadence = true;
    const auto full = runGcFrame(periodicGc);
    assert(full.beforeWaitGcWork == incrementalgc::Work::PeriodicFull && fullGcCalls == 1);
    assert(full.beforeWaitGcBudgetNs == incrementalgc::MaximumFullStartBudgetNs && measuredCalls == 2 && gcCalls == 5);
    stageFrame();
    xr::pending.stableCadence = true;
    fullGcDeclines = true;
    measuredDeclines = false;
    assert(runGcFrame(periodicGc).beforeWaitGcWork == incrementalgc::Work::MeasuredEarly && fullGcCalls == 2);
    assert(measuredCalls == 3 && gcCalls == 5);

    // Use asymmetric scene content to verify upright output at the submit boundary.
    fixtureLeft=texture(LeftTop,Red);
    fixtureRight=texture(RightTop,Blue);
    checkSceneFlip=true;
    xr::flipY=true;
    xr::uiEnabled=withUI=true;
    stageFrame();
    runGcFrame({});
    assert(xr::flipReady);
    xr::traceShared=nullptr;xr::traceEnabled=false;xr::convertTimeToQPC=nullptr;
    xr::context->ClearState();fixtureSwap.Reset();DestroyWindow(window);
    puts("Trace records isolate injected queue/acquire/desktop delays, retain display clock/pose/pair IDs and tolerate conversion failure; off mode emits no trace. Production Begin/Present with WARP: stereo/UI releases precede EndFrame; VR-first and legacy mirror order; frame barrier, rendered pose/time, incomplete pair, menu, shouldRender=false and runtime period changes preserved.");
}
