#include "DesktopMirror.h"
#include "FlipBlit.h"
#include <cassert>
#include <cstdio>
#include <vector>
using Microsoft::WRL::ComPtr;
int main(){
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;D3D_FEATURE_LEVEL feature{};
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&feature,&context)));
    auto texture=[&](unsigned width,unsigned height,const uint32_t* data,UINT flags){
        D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=height;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_TYPELESS;d.SampleDesc.Count=1;d.BindFlags=flags;D3D11_SUBRESOURCE_DATA init{data,width*4,0};ComPtr<ID3D11Texture2D> result;assert(SUCCEEDED(device->CreateTexture2D(&d,data?&init:nullptr,&result)));return result;
    };
    const uint32_t colors[]={0xff0000ff,0xff00ff00,0xffff0000,0xffffffff}; // RGBA red, green, blue, white.
    auto scene=texture(2,2,colors,D3D11_BIND_SHADER_RESOURCE);auto target=texture(2,2,nullptr,D3D11_BIND_RENDER_TARGET);
    auto sentinel=texture(1,1,nullptr,D3D11_BIND_RENDER_TARGET);ComPtr<ID3D11RenderTargetView> sentinelView;D3D11_RENDER_TARGET_VIEW_DESC viewDesc{};viewDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;viewDesc.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;assert(SUCCEEDED(device->CreateRenderTargetView(sentinel.Get(),&viewDesc,&sentinelView)));
    auto rtv=sentinelView.Get();context->OMSetRenderTargets(1,&rtv,nullptr);D3D11_VIEWPORT viewport{3,5,17,19,.2f,.8f};context->RSSetViewports(1,&viewport);
    DesktopMirror mirror;assert(mirror.Initialize(device.Get(),context.Get()));
    auto read=[&](ID3D11Texture2D* input){D3D11_TEXTURE2D_DESC d{};input->GetDesc(&d);unsigned width=d.Width,height=d.Height;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;assert(SUCCEEDED(device->CreateTexture2D(&d,nullptr,&staging)));context->CopyResource(staging.Get(),input);D3D11_MAPPED_SUBRESOURCE map{};assert(SUCCEEDED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map)));std::vector<uint32_t> result;for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)result.push_back(((uint32_t*)((char*)map.pData+y*map.RowPitch))[x]);context->Unmap(staging.Get(),0);return result;};
    assert(mirror.Copy(scene.Get(),nullptr,target.Get(),true,false));auto flipped=read(target.Get());assert(flipped==std::vector<uint32_t>({colors[2],colors[3],colors[0],colors[1]}));
    assert(mirror.Copy(scene.Get(),nullptr,target.Get(),false,false));assert(read(target.Get())==std::vector<uint32_t>(colors,colors+4));
    const uint32_t overlay[]={0xff00ffff,0,0,0};auto ui=texture(2,2,overlay,D3D11_BIND_SHADER_RESOURCE);
    assert(mirror.Copy(scene.Get(),ui.Get(),target.Get(),true,false));auto composite=read(target.Get());assert(composite[0]==overlay[0]&&composite[1]==colors[3]&&composite[2]==colors[0]&&composite[3]==colors[1]);
    assert(mirror.Copy(scene.Get(),ui.Get(),target.Get(),false,true));composite=read(target.Get());assert(composite[2]==overlay[0]&&composite[0]==colors[0]);
    // Center crop keeps aspect without stretching a tall eye into a wide window.
    const uint32_t tallColors[]={0xff0000ff,0xff0000ff,0xff00ff00,0xff00ff00,0xffff0000,0xffff0000,0xffffffff,0xffffffff};auto tall=texture(2,4,tallColors,D3D11_BIND_SHADER_RESOURCE);
    assert(mirror.Copy(tall.Get(),nullptr,target.Get(),false,false));assert(read(target.Get())==std::vector<uint32_t>({0xff00ff00,0xff00ff00,0xffff0000,0xffff0000}));
    assert(!mirror.Copy(scene.Get(),nullptr,scene.Get(),false,false));
    ComPtr<ID3D11RenderTargetView> restored;context->OMGetRenderTargets(1,&restored,nullptr);assert(restored.Get()==sentinelView.Get());D3D11_VIEWPORT restoredViewport{};UINT n=1;context->RSGetViewports(&n,&restoredViewport);assert(n==1&&memcmp(&viewport,&restoredViewport,sizeof(viewport))==0);
    // A real hidden DXGI swapchain catches private-state backbuffer retention.
    auto window=CreateWindowExW(0,L"STATIC",L"AmerzoneVR mirror fixture",WS_OVERLAPPED,0,0,16,16,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);assert(window);
    ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIFactory> factory;assert(SUCCEEDED(device.As(&dxgi))&&SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))));DXGI_SWAP_CHAIN_DESC sd{};sd.BufferDesc.Width=sd.BufferDesc.Height=2;sd.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=1;sd.OutputWindow=window;sd.Windowed=TRUE;sd.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;ComPtr<IDXGISwapChain> swap;assert(SUCCEEDED(factory->CreateSwapChain(device.Get(),&sd,&swap)));
    {ComPtr<ID3D11Texture2D> back;assert(SUCCEEDED(swap->GetBuffer(0,IID_PPV_ARGS(&back))));assert(mirror.Copy(scene.Get(),ui.Get(),back.Get(),true,true));}
    assert(SUCCEEDED(swap->ResizeBuffers(1,4,4,DXGI_FORMAT_UNKNOWN,0)));swap.Reset();DestroyWindow(window);
    // Production batched transport must retain both eye images and refresh its
    // sources transactionally across reloads and bounded target-cache eviction.
    for(auto format:{DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}){
        FlipBlit transfer;assert(transfer.Initialize(device.Get(),context.Get(),scene.Get(),ui.Get(),format));
        for(unsigned generation=0;generation<20;++generation){
            uint32_t rightColors[]={colors[3],colors[2],colors[1],colors[0]};auto left=texture(2,2,colors,D3D11_BIND_SHADER_RESOURCE);auto right=texture(2,2,rightColors,D3D11_BIND_SHADER_RESOURCE);
            auto l=texture(2,2,nullptr,D3D11_BIND_RENDER_TARGET),r=texture(2,2,nullptr,D3D11_BIND_RENDER_TARGET),legacy=texture(2,2,nullptr,D3D11_BIND_RENDER_TARGET);
            assert(transfer.BindSources(left.Get(),right.Get(),format));assert(transfer.BindSources(left.Get(),right.Get(),format));assert(transfer.CopyPair(l.Get(),r.Get(),format,2,2));
            assert(read(l.Get())==std::vector<uint32_t>({colors[2],colors[3],colors[0],colors[1]}));assert(read(r.Get())==std::vector<uint32_t>({rightColors[2],rightColors[3],rightColors[0],rightColors[1]}));
            assert(transfer.Copy(0,legacy.Get(),format,2,2));assert(read(l.Get())==read(legacy.Get()));
            auto unsupported=texture(2,2,nullptr,D3D11_BIND_RENDER_TARGET);assert(!transfer.BindSources(scene.Get(),unsupported.Get(),format));assert(transfer.CopyPair(l.Get(),r.Get(),format,2,2));assert(read(l.Get())==read(legacy.Get()));
        }
    }
    context->OMGetRenderTargets(1,&restored,nullptr);assert(restored.Get()==sentinelView.Get());n=1;context->RSGetViewports(&n,&restoredViewport);assert(memcmp(&viewport,&restoredViewport,sizeof(viewport))==0);
    puts("GPU mirror/UI/crop/state/resize plus 40 batched stereo source/target generations, legacy equality and failed-rebind preservation passed.");
}
