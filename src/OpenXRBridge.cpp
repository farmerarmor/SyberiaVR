#include "OpenXRBridge.h"
#include "Log.h"
#include "VRMath.h"
#include "FlipBlit.h"
#include "UIBlit.h"
#include "DesktopMirror.h"
#include "BufferUploads.h"
#include "GpuPassTrace.h"
#include "VRStatus.h"
#include <MinHook.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <vector>
#include <new>
using Microsoft::WRL::ComPtr;
namespace xr { namespace {
XrInstance instance{};XrSystemId system{};XrSession session{};XrSpace space{},viewSpace{};
XrSwapchain chains[2]{},uiChain{},menuChain{};
std::vector<XrSwapchainImageD3D11KHR> images[2],uiImages,menuImages;
XrSwapchain statusChain{};
std::vector<XrSwapchainImageD3D11KHR> statusImages;
uint64_t uploadedStatus{};
uint32_t maxLayers{2};
bool statusUnavailable{};
std::atomic<XrSessionState> state{XR_SESSION_STATE_UNKNOWN};
std::atomic<bool> ready{},running{},frameOpen{},planOpen{},capture{},menu{};
std::atomic<bool> graphicsReady{};
std::atomic<uint32_t> width{},height{},completed{};
std::atomic<uint64_t> published{},uiPublished{},anchorGeneration{};
PairStamp stamp{};Frame pending{};
int64_t nextBeforeWaitGcQpc{};
std::atomic<bool> traceEnabled{};HANDLE traceMapping{};frametrace::Shared* traceShared{};
frametrace::Times publishedTimes{};std::atomic<int64_t> graphicsMarkerTicks{};
thread_local int64_t acquireTraceTicks{};
PFN_xrConvertTimeToWin32PerformanceCounterKHR convertTimeToQPC{};
UIPlacement uiPlacement{};
ComPtr<ID3D11Texture2D> source[2],uiSource;
ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
HANDLE frameDone=CreateEventW(nullptr,TRUE,TRUE,nullptr);
HRESULT (STDMETHODCALLTYPE* originalPresent)(IDXGISwapChain*,UINT,UINT);
bool stopping{},terminal{},compositorFlip{},flipY=true,uiFlip=true,uiEnabled=true,flipReady{},anchorValid{};
bool batchTransfers=true,submitBeforeMirror=true,desktopMirror{};std::atomic<bool> mirrorFailed{};DesktopMirror mirrorBlit;
uint64_t anchorSeen{},freshPairs{},lastReport{};
uint32_t uiWidth{},uiHeight{},menuWidth{},menuHeight{};
DXGI_FORMAT sceneFormat{},uiFormat{},menuFormat{};
XrPosef anchor{};FlipBlit flipBlit,uiBlit;UIBlit menuBlit;
int64_t ClockTicks(){LARGE_INTEGER value{};QueryPerformanceCounter(&value);return value.QuadPart;}
int64_t ClockFrequency(){static const auto frequency=[](){LARGE_INTEGER value{};QueryPerformanceFrequency(&value);return value.QuadPart;}();return frequency;}
double TickMilliseconds(int64_t ticks){static const auto scale=1000.0/ClockFrequency();return ticks*scale;}
int64_t TickNanoseconds(int64_t ticks){static const auto scale=1e9/ClockFrequency();return static_cast<int64_t>(ticks*scale);}
void InitializeTrace(){
    if(!traceEnabled||traceShared)return;
    traceMapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(frametrace::Shared),frametrace::Name(GetCurrentProcessId()).c_str());
    if(!traceMapping||GetLastError()==ERROR_ALREADY_EXISTS){if(traceMapping)CloseHandle(traceMapping);traceMapping=nullptr;traceEnabled=false;Log("Frame trace mapping unavailable; renderer continues unchanged");return;}
    traceShared=(frametrace::Shared*)MapViewOfFile(traceMapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(frametrace::Shared));
    if(!traceShared){CloseHandle(traceMapping);traceMapping=nullptr;traceEnabled=false;return;}
    new(traceShared)frametrace::Shared{};LARGE_INTEGER frequency{},counter{};QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&counter);FILETIME time{};GetSystemTimePreciseAsFileTime(&time);
    traceShared->pid=GetCurrentProcessId();traceShared->frequency=frequency.QuadPart;traceShared->qpcBase=counter.QuadPart;traceShared->filetimeBase=(uint64_t(time.dwHighDateTime)<<32)|time.dwLowDateTime;traceShared->ready.store(1,std::memory_order_release);
    Log("Per-frame trace enabled: bounded IPC ring; collector performs file I/O in a separate process");
}
struct PacingStats {
    uint64_t frames{},pairs{};int64_t start{};double event{},runtime{},work{},end{},mirror{},desktop{},period{},maxXRWait{},maxWork{},maxDesktop{};
    void Add(const Frame& frame,bool submitted,int64_t presentStart,int64_t submittedAt,int64_t endTicks,int64_t mirrorTicks,int64_t desktopTicks,int64_t done){
        if(!frames)start=presentStart;++frames;pairs+=submitted;
        event+=TickMilliseconds(frame.eventWaitTicks);runtime+=TickMilliseconds(frame.runtimeWaitTicks);work+=TickMilliseconds(submittedAt-frame.readyTicks);
        end+=TickMilliseconds(endTicks);mirror+=TickMilliseconds(mirrorTicks);desktop+=TickMilliseconds(desktopTicks);period+=frame.period*1e-6;
        maxXRWait=std::max(maxXRWait,TickMilliseconds(frame.runtimeWaitTicks));maxWork=std::max(maxWork,TickMilliseconds(submittedAt-frame.readyTicks));maxDesktop=std::max(maxDesktop,TickMilliseconds(desktopTicks));
        auto elapsed=TickMilliseconds(done-start);if(elapsed<5000)return;
        Log("XR pacing frames=%llu fresh=%llu rate=%.2f requestedPeriodMs=%.3f meanEventWaitMs=%.3f meanXRWaitMs=%.3f meanWorkToSubmitMs=%.3f meanEndFrameMs=%.3f meanMirrorMs=%.3f meanDesktopPresentMs=%.3f maxXRWaitMs=%.3f maxWorkToSubmitMs=%.3f maxDesktopPresentMs=%.3f state=%d (CPU timings, not GPU)",frames,pairs,pairs*1000.0/elapsed,period/frames,event/frames,runtime/frames,work/frames,end/frames,mirror/frames,desktop/frames,maxXRWait,maxWork,maxDesktop,state.load());
        bufferuploads::Report();
        *this={};
    }
} pacing;
bool Check(XrResult result,const char* name){if(XR_FAILED(result)){Log("OpenXR %s failed %d",name,result);return false;}return true;}
void Poll(){
    if(!instance)return;XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while(xrPollEvent(instance,&event)==XR_SUCCESS){
        if(event.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED){const auto next=((XrEventDataSessionStateChanged*)&event)->state;state.store(next,std::memory_order_release);Log("OpenXR session state=%d",next);
            if(next==XR_SESSION_STATE_READY){XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};info.primaryViewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;running=Check(xrBeginSession(session,&info),"xrBeginSession");}
            if(next==XR_SESSION_STATE_STOPPING){running=false;if(frameOpen.load())stopping=true;else xrEndSession(session);}
            if(next==XR_SESSION_STATE_EXITING||next==XR_SESSION_STATE_LOSS_PENDING){running=false;ready=false;terminal=true;}
        }event={XR_TYPE_EVENT_DATA_BUFFER};
    }
}
void ResetStartup(){
    if(statusChain)xrDestroySwapchain(statusChain);
    statusChain=XR_NULL_HANDLE;statusImages.clear();uploadedStatus=0;statusUnavailable=false;maxLayers=2;
    if(viewSpace)xrDestroySpace(viewSpace);if(space)xrDestroySpace(space);if(session)xrDestroySession(session);if(instance)xrDestroyInstance(instance);
    viewSpace=space=XR_NULL_HANDLE;session=XR_NULL_HANDLE;instance=XR_NULL_HANDLE;system=XR_NULL_SYSTEM_ID;convertTimeToQPC=nullptr;
}
bool Initialize(IDXGISwapChain* swap){
    traceEnabled=GetPrivateProfileIntW(L"Debug",L"FrameTrace",0,(modulePath.parent_path()/L"SyberiaVR.ini").c_str())!=0;InitializeTrace();
    if(FAILED(swap->GetDevice(IID_PPV_ARGS(&device)))){Log("D3D11 device missing; launcher must select -force-d3d11");return false;}
    graphicsReady.store(true,std::memory_order_release);
    device->GetImmediateContext(&context);ComPtr<ID3D11Multithread> multithread;if(SUCCEEDED(context.As(&multithread)))multithread->SetMultithreadProtected(TRUE);
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};strcpy_s(info.applicationInfo.applicationName,"SyberiaVR experimental");info.applicationInfo.applicationVersion=2;info.applicationInfo.apiVersion=XR_MAKE_VERSION(1,0,0);
    uint32_t count{};if(!Check(xrEnumerateInstanceExtensionProperties(nullptr,0,&count,nullptr),"enumerate extensions"))return false;
    std::vector<XrExtensionProperties> available(count,{XR_TYPE_EXTENSION_PROPERTIES});if(!Check(xrEnumerateInstanceExtensionProperties(nullptr,count,&count,available.data()),"enumerate extensions"))return false;
    std::vector<const char*> extensions{XR_KHR_D3D11_ENABLE_EXTENSION_NAME};compositorFlip=false;
    for(auto& e:available)if(!strcmp(e.extensionName,XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME)){compositorFlip=true;extensions.push_back(XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME);}
    bool clockConversion=false;
    if(traceEnabled)for(auto& e:available)if(!strcmp(e.extensionName,XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME)){extensions.push_back(XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME);clockConversion=true;break;}
    info.enabledExtensionCount=(uint32_t)extensions.size();info.enabledExtensionNames=extensions.data();if(!Check(xrCreateInstance(&info,&instance),"xrCreateInstance"))return false;
    if(clockConversion)xrGetInstanceProcAddr(instance,"xrConvertTimeToWin32PerformanceCounterKHR",(PFN_xrVoidFunction*)&convertTimeToQPC);
    if(traceEnabled)Log("Frame trace predicted-display/QPC conversion available=%d (display prediction is not a compositor deadline)",convertTimeToQPC!=nullptr);
    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};xrGetInstanceProperties(instance,&props);Log("OpenXR runtime=%s requestedAPI=1.0",props.runtimeName);
    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};systemInfo.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;if(!Check(xrGetSystem(instance,&systemInfo,&system),"xrGetSystem"))return false;
    XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_SUCCEEDED(xrGetSystemProperties(instance, system, &systemProperties)))
        maxLayers = systemProperties.graphicsProperties.maxLayerCount;
    PFN_xrGetD3D11GraphicsRequirementsKHR requirementsFunction{};xrGetInstanceProcAddr(instance,"xrGetD3D11GraphicsRequirementsKHR",(PFN_xrVoidFunction*)&requirementsFunction);
    XrGraphicsRequirementsD3D11KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};if(!requirementsFunction||!Check(requirementsFunction(instance,system,&requirements),"D3D11 requirements"))return false;
    ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC desc{};if(FAILED(device.As(&dxgi))||FAILED(dxgi->GetAdapter(&adapter))||FAILED(adapter->GetDesc(&desc)))return false;
    if(memcmp(&desc.AdapterLuid,&requirements.adapterLuid,sizeof(LUID))||device->GetFeatureLevel()<requirements.minFeatureLevel){Log("Runtime/game D3D11 adapter or feature-level mismatch");return false;}
    XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};binding.device=device.Get();XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};sessionInfo.next=&binding;sessionInfo.systemId=system;
    if(!Check(xrCreateSession(instance,&sessionInfo,&session),"xrCreateSession"))return false;
    XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};reference.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;reference.poseInReferenceSpace.orientation.w=1;
    if(!Check(xrCreateReferenceSpace(session,&reference,&space),"local reference space"))return false;reference.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_VIEW;
    if(!Check(xrCreateReferenceSpace(session,&reference,&viewSpace),"view reference space"))return false;
    if(!Check(xrEnumerateViewConfigurationViews(instance,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,0,&count,nullptr),"view count")||count!=2)return false;
    XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}};if(!Check(xrEnumerateViewConfigurationViews(instance,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,2,&count,views),"view configuration"))return false;
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";float scale=std::clamp(GetPrivateProfileIntW(L"Render",L"ResolutionPercent",100,ini.c_str()),25u,150u)*.01f;
    batchTransfers=GetPrivateProfileIntW(L"Performance",L"BatchEyeTransfers",1,ini.c_str())!=0;
    submitBeforeMirror=GetPrivateProfileIntW(L"Performance",L"SubmitBeforeMirror",1,ini.c_str())!=0;
    width=std::min(views[0].maxImageRectWidth,((uint32_t)(std::max(views[0].recommendedImageRectWidth,views[1].recommendedImageRectWidth)*scale)+1)&~1u);
    height=std::min(views[0].maxImageRectHeight,((uint32_t)(std::max(views[0].recommendedImageRectHeight,views[1].recommendedImageRectHeight)*scale)+1)&~1u);
    flipY=GetPrivateProfileIntW(L"Render",L"FlipY",1,ini.c_str())!=0;uiFlip=GetPrivateProfileIntW(L"UI",L"FlipY",1,ini.c_str())!=0;uiEnabled=GetPrivateProfileIntW(L"UI",L"Enabled",1,ini.c_str())!=0;
    Log("OpenXR eye target=%ux%u recommended=%ux%u scale=%.2f flip=%d compositorFlip=%d UI=%d",width.load(),height.load(),views[0].recommendedImageRectWidth,views[0].recommendedImageRectHeight,scale,flipY,compositorFlip,uiEnabled);
    bufferuploads::Install(device.Get(), context.Get());
    if (GetPrivateProfileIntW(L"Debug", L"GpuPassTrace", 0, ini.c_str()))
        gpupasstrace::BindDevice(device.Get(), context.Get());
    ready.store(true,std::memory_order_release);return true;
}
DXGI_FORMAT SRGB(DXGI_FORMAT format){switch(format){case DXGI_FORMAT_R8G8B8A8_TYPELESS:case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;case DXGI_FORMAT_B8G8R8A8_TYPELESS:case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;default:return DXGI_FORMAT_UNKNOWN;}}
bool CreateChain(XrSwapchain& chain,std::vector<XrSwapchainImageD3D11KHR>& output,uint32_t w,uint32_t h,DXGI_FORMAT format){
    uint32_t count{};if(!Check(xrEnumerateSwapchainFormats(session,0,&count,nullptr),"format count"))return false;std::vector<int64_t> formats(count);if(!Check(xrEnumerateSwapchainFormats(session,count,&count,formats.data()),"swapchain formats")||std::find(formats.begin(),formats.end(),(int64_t)format)==formats.end()){Log("Runtime lacks source-compatible sRGB format=%d",format);return false;}
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};ci.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;ci.format=format;ci.sampleCount=1;ci.width=w;ci.height=h;ci.faceCount=1;ci.arraySize=1;ci.mipCount=1;
    if(!Check(xrCreateSwapchain(session,&ci,&chain),"xrCreateSwapchain"))return false;
    bool ok=Check(xrEnumerateSwapchainImages(chain,0,&count,nullptr),"image count");output.resize(count,{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    if(ok)ok=Check(xrEnumerateSwapchainImages(chain,count,&count,(XrSwapchainImageBaseHeader*)output.data()),"swapchain images");
    if(!ok){xrDestroySwapchain(chain);chain=XR_NULL_HANDLE;output.clear();}return ok;
}
bool SceneChains(){
    if(chains[0]&&chains[1])return true;
    D3D11_TEXTURE2D_DESC d[2]{};for(int i=0;i<2;++i)source[i]->GetDesc(&d[i]);
    if(d[0].Width!=width||d[0].Height!=height||d[0].SampleDesc.Count!=1||memcmp(&d[0],&d[1],sizeof(d[0]))){Log("Eye sources do not match the XR target");return false;}
    sceneFormat=SRGB(d[0].Format);if(!sceneFormat)return false;
    for(int i=0;i<2;++i)if(!chains[i]&&!CreateChain(chains[i],images[i],width,height,sceneFormat))return false;
    return true;
}
struct Lease {XrSwapchain chain{};uint32_t index{};bool waited{};
    bool Acquire(XrSwapchain c){auto start=traceEnabled?ClockTicks():0;chain=c;XrSwapchainImageAcquireInfo a{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};if(!Check(xrAcquireSwapchainImage(c,&a,&index),"acquire image")){chain=XR_NULL_HANDLE;if(start)acquireTraceTicks+=ClockTicks()-start;return false;}XrSwapchainImageWaitInfo w{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};w.timeout=XR_INFINITE_DURATION;waited=Check(xrWaitSwapchainImage(c,&w),"wait image");if(start)acquireTraceTicks+=ClockTicks()-start;return waited;}
    bool Release() {
        if (!chain || !waited)
            return false;
        waited = false;
        XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        return Check(xrReleaseSwapchainImage(chain, &info), "release image");
    }
    ~Lease(){if(waited)Release();}
};
void SaveBMP(ID3D11Texture2D* texture,const wchar_t* label,uint64_t pair){
    if(!texture||!device)return;D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);auto format=SRGB(d.Format);if(!format)return;
    auto stagingDesc=d;stagingDesc.Usage=D3D11_USAGE_STAGING;stagingDesc.BindFlags=stagingDesc.MiscFlags=0;stagingDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;if(FAILED(device->CreateTexture2D(&stagingDesc,nullptr,&staging)))return;context->CopyResource(staging.Get(),texture);D3D11_MAPPED_SUBRESOURCE map{};if(FAILED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map)))return;
    auto folder=modulePath.parent_path()/L"captures";std::error_code ec;std::filesystem::create_directories(folder,ec);auto path=folder/(L"pair-"+std::to_wstring(pair)+L"-"+label+L".bmp");
    BITMAPFILEHEADER fh{};BITMAPINFOHEADER ih{};ih.biSize=sizeof(ih);ih.biWidth=d.Width;ih.biHeight=-(LONG)d.Height;ih.biPlanes=1;ih.biBitCount=32;ih.biSizeImage=d.Width*d.Height*4;fh.bfType=0x4d42;fh.bfOffBits=sizeof(fh)+sizeof(ih);fh.bfSize=fh.bfOffBits+ih.biSizeImage;
    std::ofstream output(path,std::ios::binary);output.write((char*)&fh,sizeof(fh));output.write((char*)&ih,sizeof(ih));std::vector<unsigned char> row(d.Width*4);bool rgba=format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    for(uint32_t y=0;y<d.Height;++y){auto input=(unsigned char*)map.pData+y*map.RowPitch;for(uint32_t x=0;x<d.Width;++x){row[x*4]=input[x*4+(rgba?2:0)];row[x*4+1]=input[x*4+1];row[x*4+2]=input[x*4+(rgba?0:2)];row[x*4+3]=input[x*4+3];}output.write((char*)row.data(),row.size());}
    context->Unmap(staging.Get(),0);Log("Captured %ls",path.c_str());
}
void SavePair(){
    SaveBMP(source[0].Get(),L"left",stamp.pair);SaveBMP(source[1].Get(),L"right",stamp.pair);if(uiSource&&uiPublished==stamp.pair)SaveBMP(uiSource.Get(),L"ui",stamp.pair);
    std::ofstream json(modulePath.parent_path()/L"captures"/(L"pair-"+std::to_wstring(stamp.pair)+L".json"));
    json<<"{\n  \"pair\": "<<stamp.pair<<",\n  \"unityFrame\": "<<stamp.unityFrame<<",\n  \"eyeMask\": "<<stamp.eyes<<",\n  \"renderMarker\": "<<completed.load()<<",\n  \"xrDisplayTime\": "<<pending.time<<",\n  \"xrShouldRender\": "<<(pending.render?"true":"false")<<",\n  \"rawRenderTextures\": true\n}\n";
}
bool CopyUI(){
    if(!uiEnabled||!uiSource||uiPublished!=pending.id)return false;D3D11_TEXTURE2D_DESC d{};uiSource->GetDesc(&d);
    if(uiChain&&(uiWidth!=d.Width||uiHeight!=d.Height)){xrDestroySwapchain(uiChain);uiChain=XR_NULL_HANDLE;uiImages.clear();}
    if(!uiChain){uiWidth=d.Width;uiHeight=d.Height;uiFormat=SRGB(d.Format);if(!uiFormat||!CreateChain(uiChain,uiImages,uiWidth,uiHeight,uiFormat))return false;
        if(uiFlip&&!compositorFlip&&!uiBlit.Initialize(device.Get(),context.Get(),uiSource.Get(),uiSource.Get(),uiFormat))return false;}
    Lease lease;if(!lease.Acquire(uiChain))return false;auto target=uiImages[lease.index].texture;
    if(uiFlip&&!compositorFlip){if(!uiBlit.BindSources(uiSource.Get(),uiSource.Get(),uiFormat))return false;return uiBlit.Copy(0,target,uiFormat,uiWidth,uiHeight);}context->CopyResource(target,uiSource.Get());return true;
}
bool CopyMenu(IDXGISwapChain* swap){
    ComPtr<ID3D11Texture2D> back;if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back))))return false;D3D11_TEXTURE2D_DESC d{};back->GetDesc(&d);
    if(menuChain&&(menuWidth!=d.Width||menuHeight!=d.Height)){xrDestroySwapchain(menuChain);menuChain=XR_NULL_HANDLE;menuImages.clear();}
    if(!menuChain){menuWidth=d.Width;menuHeight=d.Height;menuFormat=SRGB(d.Format);if(!menuFormat||d.SampleDesc.Count!=1||!CreateChain(menuChain,menuImages,menuWidth,menuHeight,menuFormat))return false;}
    Lease lease;if(!lease.Acquire(menuChain))return false;auto target=menuImages[lease.index].texture;context->CopyResource(target,back.Get());if(menuBlit.Initialize(device.Get(),context.Get()))menuBlit.Cursor(swap,target,menuFormat);return true;
}
bool StatusLayer(XrCompositionLayerQuad& layer) {
    if (statusUnavailable || !viewSpace)
        return false;
    vrstatus::Message message;
    if (!vrstatus::ReadActive(uploadedStatus, message))
        return false;

    if (message.generation) {
        std::vector<uint32_t> pixels;
        if (!vrstatus::Draw(message, pixels)) {
            statusUnavailable = true;
            Log("Headset status text unavailable");
            return false;
        }
        if (!statusChain &&
            !CreateChain(statusChain, statusImages, vrstatus::Width, vrstatus::Height, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) &&
            !CreateChain(statusChain, statusImages, vrstatus::Width, vrstatus::Height, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) {
            statusUnavailable = true;
            return false;
        }
        Lease lease;
        if (!lease.Acquire(statusChain) || lease.index >= statusImages.size()) {
            statusUnavailable = true;
            return false;
        }
        context->UpdateSubresource(statusImages[lease.index].texture, 0, nullptr, pixels.data(),
            vrstatus::Width * sizeof(uint32_t), 0);
        if (!lease.Release()) {
            statusUnavailable = true;
            return false;
        }
        uploadedStatus = message.generation;
    }
    if (!uploadedStatus)
        return false;

    layer.space = viewSpace;
    layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    layer.pose.orientation.w = 1.f;
    layer.pose.position = {0.f, 0.25f, -1.10f};
    layer.size = {0.46f, 0.46f * vrstatus::Height / vrstatus::Width};
    layer.subImage.swapchain = statusChain;
    layer.subImage.imageRect.extent = {vrstatus::Width, vrstatus::Height};
    return true;
}
void Anchor(){
    if(anchorValid&&anchorSeen==anchorGeneration.load())return;auto a=pending.views[0].pose.position,b=pending.views[1].pose.position;auto r=pending.views[0].pose.orientation;auto q=Yaw({r.x,r.y,r.z,r.w});auto offset=Rotate(q,{0,0,-1.5f});
    anchor.position={(a.x+b.x)*.5f+offset.x,(a.y+b.y)*.5f+offset.y,(a.z+b.z)*.5f+offset.z};anchor.orientation={q.x,q.y,q.z,q.w};anchorSeen=anchorGeneration.load();anchorValid=true;
}
HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* swap,UINT sync,UINT flags){
    if(flags&DXGI_PRESENT_TEST)return originalPresent(swap,sync,flags);
    DXGI_SWAP_CHAIN_DESC swapDesc{};if(FAILED(swap->GetDesc(&swapDesc)))return originalPresent(swap,sync,flags);DWORD pid{};GetWindowThreadProcessId(swapDesc.OutputWindow,&pid);if(pid!=GetCurrentProcessId())return originalPresent(swap,sync,flags);
    static uint64_t retryAt{};if(!ready&&!terminal&&GetTickCount64()>=retryAt){retryAt=GetTickCount64()+5000;if(!Initialize(swap))ResetStartup();}
    if(instance)Poll();
    bool hasPlan=planOpen.load(std::memory_order_acquire);
    uint64_t publishedId=published.load(std::memory_order_acquire);uint32_t rendered=completed.load(std::memory_order_acquire);
    bool captureRecorded=false;
    if(capture&&publishedId&&stamp.eyes==3&&rendered==(uint32_t)publishedId&&source[0]&&source[1]){capture=false;captureRecorded=true;SavePair();}
    auto presentStart=ClockTicks();const bool traceThis=traceEnabled.load(std::memory_order_relaxed)&&traceShared;frametrace::Sample trace{};acquireTraceTicks=0;Frame finished{};bool hadFrame{},submittedPair{};int64_t submittedAt{},endTicks{},mirrorTicks{};
    if(frameOpen.load(std::memory_order_acquire)){
        hadFrame=true;finished=pending;
        if(traceThis){trace.pair=finished.id;trace.unityFrame=finished.unityFrame;trace.xrTime=finished.time;trace.xrPeriod=finished.period;trace.displayQpc=finished.displayQpc;trace.beginQpc=finished.beginQpc;trace.eventWaitTicks=finished.eventWaitTicks;trace.xrWaitTicks=finished.runtimeWaitTicks;trace.readyQpc=finished.readyTicks;trace.presentEnter=presentStart;
            trace.beforeWaitGcEnabled=finished.beforeWaitGcEnabled;trace.beforeWaitGcBudgetNs=finished.beforeWaitGcBudgetNs;trace.beforeWaitGcTicks=finished.beforeWaitGcTicks;trace.beforeWaitGcWork=static_cast<uint64_t>(finished.beforeWaitGcWork);
            trace.flags=(uint64_t(state.load())<<32)|(finished.render?2:0)|(menu?8:0)|(captureRecorded?16:0)|((!chains[0]||!chains[1]||(menu&&!menuChain))?32:0)|((desktopMirror&&publishedId==finished.id)?64:0)|(uint64_t(stamp.eyes)<<8);
            if(publishedId==finished.id)trace.main=publishedTimes;if(rendered==(uint32_t)finished.id)trace.graphicsMarker=graphicsMarkerTicks.load(std::memory_order_acquire);}

        bool valid=pending.render&&CompletePair({pending.id,pending.unityFrame,3},stamp,rendered)&&publishedId==pending.id&&source[0]&&source[1];bool copied=false,uiCopied=false,menuCopied=false;
        const bool shaderFlip = flipY && !compositorFlip;
        XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        if(valid&&!menu&&SceneChains()){
            if (shaderFlip && !flipReady)
                flipReady = flipBlit.Initialize(device.Get(), context.Get(), source[0].Get(), source[1].Get(), sceneFormat);
            Lease leases[2];
            if ((!shaderFlip || flipReady) && leases[0].Acquire(chains[0]) && leases[1].Acquire(chains[1])) {
                gpupasstrace::BeginTransfer(pending.id);
                bool batched=batchTransfers&&shaderFlip;
                if(batched&&!flipBlit.CopyPair(images[0][leases[0].index].texture,images[1][leases[1].index].texture,sceneFormat,width,height)){batchTransfers=false;batched=false;Log("Batched eye transfers unavailable; restoring individual transfers");}
                copied = true;
                for (int eye = 0; eye < 2; ++eye) {
                    auto target = images[eye][leases[eye].index].texture;
                    if (!batched) {
                        if (shaderFlip)
                            copied = flipBlit.Copy(eye, target, sceneFormat, width, height) && copied;
                        else
                            context->CopyResource(target, source[eye].Get());
                    }
                    auto& view = views[eye];
                    view.pose = pending.views[eye].pose;
                    view.fov = pending.views[eye].fov;
                    view.subImage.swapchain = chains[eye];
                    view.subImage.imageRect.extent = {static_cast<int32_t>(width.load()), static_cast<int32_t>(height.load())};
                }
                if(copied)++freshPairs;
            }
        }
        if(pending.render){if(menu)menuCopied=CopyMenu(swap);else if(copied)uiCopied=CopyUI();}
        gpupasstrace::Finish(pending.id, copied && !captureRecorded);
        if(traceThis){trace.copiesDone=ClockTicks();trace.acquireTicks=acquireTraceTicks;}
        auto drawMirror=[&]{
            auto begin=ClockTicks();
            if(valid&&desktopMirror&&!menu&&!mirrorFailed.load(std::memory_order_acquire)){
                ComPtr<ID3D11Texture2D> back;auto overlay=uiPublished==pending.id?uiSource.Get():nullptr;
                if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back)))||!mirrorBlit.Initialize(device.Get(),context.Get())||!mirrorBlit.Copy(source[0].Get(),overlay,back.Get(),flipY,uiFlip)){
                    mirrorFailed.store(true,std::memory_order_release);Log("Desktop eye mirror unavailable; restoring native desktop world render");
                }
            }
            mirrorTicks+=ClockTicks()-begin;
        };
        if(!submitBeforeMirror)drawMirror();
        XrCompositionLayerImageLayoutFB layout{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};layout.flags=XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};projection.space=space;projection.viewCount=2;projection.views=views;if(flipY&&compositorFlip)projection.next=&layout;
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};quad.space=space;quad.eyeVisibility=XR_EYE_VISIBILITY_BOTH;Anchor();quad.pose=anchor;quad.size={1.8f,1.8f*(menuCopied?menuHeight:uiHeight)/std::max(1u,menuCopied?menuWidth:uiWidth)};
        quad.subImage.swapchain=menuCopied?menuChain:uiChain;quad.subImage.imageRect.extent={(int32_t)(menuCopied?menuWidth:uiWidth),(int32_t)(menuCopied?menuHeight:uiHeight)};
        if(uiCopied&&!menuCopied&&uiPlacement.valid){quad.pose=uiPlacement.pose;quad.size=uiPlacement.size;}
        if(!menuCopied){quad.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;if(uiFlip&&compositorFlip)quad.next=&layout;}
        XrCompositionLayerQuad statusLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
        const XrCompositionLayerBaseHeader* layers[3]{};uint32_t layerCount{};if(copied)layers[layerCount++]=(const XrCompositionLayerBaseHeader*)&projection;if(menuCopied||uiCopied)layers[layerCount++]=(const XrCompositionLayerBaseHeader*)&quad;
        if (layerCount && layerCount < maxLayers && StatusLayer(statusLayer))
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&statusLayer);
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=pending.time;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;end.layerCount=layerCount;end.layers=layerCount?layers:nullptr;submittedAt=ClockTicks();bool accepted=Check(xrEndFrame(session,&end),"xrEndFrame");auto endReturned=ClockTicks();endTicks=endReturned-submittedAt;submittedPair=copied&&accepted;
        if(traceThis){trace.submitEnter=submittedAt;trace.submitReturn=endReturned;trace.flags|=(copied?1:0)|(accepted?4:0)|(uiCopied?128:0);}
        // Private eye/UI sources stay owned until the monitor work finishes.
        // The frameDone barrier remains closed across both orders.
        if(submitBeforeMirror)drawMirror();
        if(stopping){xrEndSession(session);stopping=false;}
        if(GetTickCount64()-lastReport>5000){Log("XR pair=%llu unityFrame=%llu freshPairs=%llu eyeMask=%u marker=%u shouldRender=%d stereoSubmitted=%d UI=%d menu=%d state=%d",pending.id,pending.unityFrame,freshPairs,stamp.eyes,rendered,pending.render,copied,uiCopied,menuCopied,state.load());lastReport=GetTickCount64();}
        frameOpen.store(false,std::memory_order_release);
    }
    if(hasPlan){if(traceShared)trace.frameDoneQpc=ClockTicks();planOpen.store(false,std::memory_order_release);SetEvent(frameDone);}
    auto desktopStart=ClockTicks();auto result=originalPresent(swap,ready?0:sync,flags);auto done=ClockTicks();
    if(hadFrame&&finished.render)pacing.Add(finished,submittedPair,presentStart,submittedAt,endTicks,mirrorTicks,done-desktopStart,done);else pacing={};
    if(hadFrame&&traceThis){trace.desktopEnter=desktopStart;trace.desktopReturn=done;trace.mirrorTicks=mirrorTicks;trace.tracePublishQpc=ClockTicks();frametrace::Write(*traceShared,trace);}
    gpupasstrace::Poll();
    return result;
}
} // namespace
bool InstallPresentHook(){
    std::ifstream input(modulePath.parent_path()/L"SyberiaVR.present");uintptr_t rva{};uint32_t timestamp{},size{};input>>std::hex>>rva>>timestamp>>size;auto dxgi=GetModuleHandleW(L"dxgi.dll");if(!input||!dxgi)return false;
    auto dos=(IMAGE_DOS_HEADER*)dxgi;auto nt=(IMAGE_NT_HEADERS*)((char*)dxgi+dos->e_lfanew);if(timestamp!=nt->FileHeader.TimeDateStamp||size!=nt->OptionalHeader.SizeOfImage||rva>=size)return false;
    auto target=(char*)dxgi+rva;auto result=MH_CreateHook(target,&Present,(void**)&originalPresent);auto enabled=result==MH_OK?MH_EnableHook(target):result;Log("Present hook create=%d enable=%d RVA=%zx",result,enabled,rva);return result==MH_OK&&enabled==MH_OK;
}
bool Begin(Frame& frame, BeforeWaitGc collection){
    if(!ready.load(std::memory_order_acquire)||!running.load())return false;
    auto eventStart=ClockTicks();frame.beginQpc=eventStart;if(WaitForSingleObject(frameDone,1000)!=WAIT_OBJECT_0)return false;
    if(!ready.load(std::memory_order_acquire)||!running.load())return false;
    const auto barrierDone=ClockTicks();
    auto waitStart=barrierDone;
    frame.beforeWaitGcEnabled=(collection.step||collection.measuredStep||collection.periodicFullStep)&&collection.targetNs;
    frame.beforeWaitGcBudgetNs=0;
    frame.beforeWaitGcTicks=0;
    frame.beforeWaitGcWork=incrementalgc::Work::None;
    const bool focused=frame.beforeWaitGcEnabled&&state.load(std::memory_order_acquire)==XR_SESSION_STATE_FOCUSED;
    if(focused&&!menu&&barrierDone>=nextBeforeWaitGcQpc){
        const auto attempt=[&](incrementalgc::Work (*step)(uint64_t), uint64_t budget){
            if(!step||!budget)return false;
            const auto gcStart=ClockTicks();
            const auto work=step(budget);
            waitStart=ClockTicks();
            if(work==incrementalgc::Work::None)return false;
            frame.beforeWaitGcWork=work;
            frame.beforeWaitGcBudgetNs=budget;
            frame.beforeWaitGcTicks=waitStart-gcStart;
            if(TickNanoseconds(frame.beforeWaitGcTicks)>static_cast<int64_t>(budget)+500'000)
                nextBeforeWaitGcQpc=waitStart+ClockFrequency()/4;
            return true;
        };
        const auto sinceWakeNs = TickNanoseconds(barrierDone - pending.readyTicks);
        const bool scheduledFull = collection.periodicFullStep && pending.stableCadence &&
            attempt(collection.periodicFullStep, incrementalgc::MeasuredBeforeWaitBudgetNs(
                incrementalgc::MaximumFullStartBudgetNs, pending.period, sinceWakeNs));
        const bool measured = !scheduledFull && collection.measuredStep && pending.stableCadence &&
            attempt(collection.measuredStep, incrementalgc::MeasuredBeforeWaitBudgetNs(collection.targetNs,
                pending.period, TickNanoseconds(waitStart - pending.readyTicks)));
        if(!scheduledFull&&!measured&&pending.steadyWait){
            const auto elapsedNs=TickNanoseconds(waitStart-pending.readyTicks);
            const auto previousWaitNs=TickNanoseconds(pending.runtimeWaitTicks+
                (collection.startEarly?pending.beforeWaitGcTicks:0));
            attempt(collection.step, incrementalgc::BeforeWaitBudgetNs(collection.targetNs,pending.period,
                previousWaitNs,elapsedNs,collection.startEarly,collection.reserveOverrideNs));
        }
    }
    ResetEvent(frameDone);XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState timing{XR_TYPE_FRAME_STATE};if(!Check(xrWaitFrame(session,&wait,&timing),"xrWaitFrame")){SetEvent(frameDone);return false;}
    auto waitDone=ClockTicks();frame.eventWaitTicks=barrierDone-eventStart;frame.runtimeWaitTicks=waitDone-waitStart;frame.readyTicks=waitDone;frame.period=timing.predictedDisplayPeriod;
    XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};if(!Check(xrBeginFrame(session,&begin),"xrBeginFrame")){SetEvent(frameDone);return false;}
    frame.time=timing.predictedDisplayTime;frame.render=timing.shouldRender;
    frame.displayQpc=0;
    if(convertTimeToQPC){LARGE_INTEGER converted{};if(convertTimeToQPC(instance,frame.time,&converted)==XR_SUCCESS)frame.displayQpc=converted.QuadPart;}
    XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;locate.displayTime=frame.time;locate.space=space;XrViewState viewState{XR_TYPE_VIEW_STATE};uint32_t count{};
    bool located=Check(xrLocateViews(session,&locate,&viewState,2,&count,frame.views),"xrLocateViews");bool valid=located&&count==2&&(viewState.viewStateFlags&XR_VIEW_STATE_ORIENTATION_VALID_BIT)&&(viewState.viewStateFlags&XR_VIEW_STATE_POSITION_VALID_BIT);frame.render=frame.render&&valid;
    if(!valid)anchorValid=false;
    frame.stableCadence=false;
    frame.steadyWait=false;
    if(focused&&frame.render&&pending.render&&pending.readyTicks>0&&frame.period>0){
        const auto period=frame.period;
        const auto predictionStep=frame.time-pending.time;
        const auto wakeStepNs=TickNanoseconds(waitDone-pending.readyTicks);
        frame.stableCadence=std::abs(period-pending.period)<=period/8&&
            std::abs(predictionStep-period)<=period/8&&std::abs(wakeStepNs-period)<=period/4&&
            wakeStepNs>0;
        frame.steadyWait=frame.stableCadence&&
            TickNanoseconds(frame.runtimeWaitTicks)+TickNanoseconds(frame.beforeWaitGcTicks)>period/3;
    }
    pending=frame;published=0;uiPublished=0;completed=0;graphicsMarkerTicks=0;stamp={};frameOpen.store(true,std::memory_order_release);planOpen.store(true,std::memory_order_release);return true;
}
bool BeginDiagnostic(const Frame& frame){
    if(WaitForSingleObject(frameDone,1000)!=WAIT_OBJECT_0)return false;ResetEvent(frameDone);pending=frame;published=0;uiPublished=0;completed=0;stamp={};planOpen.store(true,std::memory_order_release);return true;
}
uint32_t Width(){return width.load();}uint32_t Height(){return height.load();}
bool GraphicsReady(){return graphicsReady.load(std::memory_order_acquire);}
void Publish(ID3D11Texture2D* left,ID3D11Texture2D* right,const PairStamp& next,bool mirror,const frametrace::Times& times){source[0]=left;source[1]=right;stamp=next;desktopMirror=mirror;publishedTimes=times;published.store(next.pair,std::memory_order_release);}
int64_t TraceTimestamp(){return traceEnabled?ClockTicks():0;}
bool MirrorAvailable(){return !mirrorFailed.load(std::memory_order_acquire);}
void PublishUI(ID3D11Texture2D* texture,uint64_t pair,const UIPlacement& placement){uiSource=texture;uiPlacement=placement;uiPublished.store(pair,std::memory_order_release);}
void MarkRendered(uint32_t pair){if(traceEnabled)graphicsMarkerTicks.store(ClockTicks(),std::memory_order_release);completed.store(pair,std::memory_order_release);}
void SetMenu(bool visible){menu=visible;}
void Recenter(){anchorGeneration.fetch_add(1);}
void RequestCapture(){capture=true;}
}
