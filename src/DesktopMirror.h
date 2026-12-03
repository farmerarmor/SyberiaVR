#pragma once
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>

// GPU-only spectator image. This never supplies or modifies either XR eye.
class DesktopMirror {
    template<class T>using Com=Microsoft::WRL::ComPtr<T>;
    Com<ID3D11Device> device;Com<ID3D11DeviceContext1> context;Com<ID3DDeviceContextState> state;
    Com<ID3D11VertexShader> vertex;Com<ID3D11PixelShader> pixel;Com<ID3D11SamplerState> sampler;Com<ID3D11Buffer> constants;
    Com<ID3D11ShaderResourceView> sceneView,uiView;ID3D11Texture2D* sceneSource{};ID3D11Texture2D* uiSource{};
    struct Params {float eye[4],ui[4],flags[4];};
    static DXGI_FORMAT Format(DXGI_FORMAT f){switch(f){case DXGI_FORMAT_R8G8B8A8_TYPELESS:case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;case DXGI_FORMAT_B8G8R8A8_TYPELESS:case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;default:return DXGI_FORMAT_UNKNOWN;}}
    bool Bind(ID3D11Texture2D* texture,ID3D11Texture2D*& source,Com<ID3D11ShaderResourceView>& view){
        if(source==texture&&view)return true;if(!texture)return false;D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);auto format=Format(d.Format);if(!format)return false;
        Com<ID3D11ShaderResourceView> next;D3D11_SHADER_RESOURCE_VIEW_DESC desc{};desc.Format=format;desc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;desc.Texture2D.MipLevels=1;
        if(FAILED(device->CreateShaderResourceView(texture,&desc,&next)))return false;view=std::move(next);source=texture;return true;
    }
public:
    bool Initialize(ID3D11Device* d,ID3D11DeviceContext* c){
        if(state)return true;device=d;Com<ID3D11Device1> d1;if(FAILED(device.As(&d1))||FAILED(c->QueryInterface(IID_PPV_ARGS(&context))))return false;
        D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0},selected{};
        Com<ID3DDeviceContextState> nextState;if(FAILED(d1->CreateDeviceContextState(0,levels,2,D3D11_SDK_VERSION,__uuidof(ID3D11Device),&selected,&nextState)))return false;
        const char* vs="struct V{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};V main(uint id:SV_VertexID){V o;float2 uv=float2((id<<1)&2,id&2);o.p=float4(uv*float2(2,-2)+float2(-1,1),0,1);o.uv=uv;return o;}";
        const char* ps="cbuffer P:register(b0){float4 eyeUV;float4 uiUV;float4 flags;}Texture2D scene:register(t0);Texture2D overlay:register(t1);SamplerState smp:register(s0);float4 main(float4 p:SV_POSITION,float2 uv:TEXCOORD0):SV_TARGET{float4 c=scene.SampleLevel(smp,eyeUV.xy+uv*eyeUV.zw,0);if(flags.x>0.5){float4 u=overlay.SampleLevel(smp,uiUV.xy+uv*uiUV.zw,0);c.rgb=u.rgb+c.rgb*(1-saturate(u.a));}return float4(c.rgb,1);}";
        Com<ID3DBlob> v,p,error;if(FAILED(D3DCompile(vs,strlen(vs),nullptr,nullptr,nullptr,"main","vs_5_0",0,0,&v,&error))||FAILED(D3DCompile(ps,strlen(ps),nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&p,&error)))return false;
        if(FAILED(device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vertex))||FAILED(device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&pixel)))return false;
        D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;if(FAILED(device->CreateSamplerState(&sd,&sampler)))return false;
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=sizeof(Params);bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(device->CreateBuffer(&bd,nullptr,&constants)))return false;state=std::move(nextState);return true;
    }
    bool Copy(ID3D11Texture2D* scene,ID3D11Texture2D* ui,ID3D11Texture2D* target,bool flipEye,bool flipUI){
        if(!state||!scene||!target||scene==target||ui==target||!Bind(scene,sceneSource,sceneView))return false;
        if(ui&&!Bind(ui,uiSource,uiView))return false;
        D3D11_TEXTURE2D_DESC src{},dst{};scene->GetDesc(&src);target->GetDesc(&dst);auto format=Format(dst.Format);if(!format||dst.SampleDesc.Count!=1||!dst.Width||!dst.Height||!src.Width||!src.Height)return false;
        Com<ID3D11RenderTargetView> output;D3D11_RENDER_TARGET_VIEW_DESC rd{};rd.Format=format;rd.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;if(FAILED(device->CreateRenderTargetView(target,&rd,&output)))return false;
        float sourceAspect=(float)src.Width/src.Height,targetAspect=(float)dst.Width/dst.Height;float u=std::min(1.f,targetAspect/sourceAspect),v=std::min(1.f,sourceAspect/targetAspect);
        Params params{{(1-u)*.5f,flipEye?(1+v)*.5f:(1-v)*.5f,u,flipEye?-v:v},{0,flipUI?1.f:0.f,1,flipUI?-1.f:1.f},{ui?1.f:0.f,0,0,0}};
        Com<ID3DDeviceContextState> saved;context->SwapDeviceContextState(state.Get(),&saved);
        context->UpdateSubresource(constants.Get(),0,nullptr,&params,0,0);auto cb=constants.Get();context->PSSetConstantBuffers(0,1,&cb);
        auto rtv=output.Get();context->OMSetRenderTargets(1,&rtv,nullptr);D3D11_VIEWPORT viewport{0,0,(float)dst.Width,(float)dst.Height,0,1};context->RSSetViewports(1,&viewport);
        context->IASetInputLayout(nullptr);context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);context->VSSetShader(vertex.Get(),nullptr,0);context->PSSetShader(pixel.Get(),nullptr,0);
        ID3D11ShaderResourceView* inputs[]={sceneView.Get(),ui?uiView.Get():nullptr};context->PSSetShaderResources(0,2,inputs);auto smp=sampler.Get();context->PSSetSamplers(0,1,&smp);context->Draw(3,0);
        // Our private context state must not retain a DXGI backbuffer reference:
        // the game needs to be able to resize or recreate its swapchain.
        context->OMSetRenderTargets(0,nullptr,nullptr);ID3D11ShaderResourceView* empty[2]{};context->PSSetShaderResources(0,2,empty);
        context->SwapDeviceContextState(saved.Get(),nullptr);return true;
    }
};
