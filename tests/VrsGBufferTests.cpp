// WARP exercises production target checks. --hardware verifies the same
// production callbacks with NVAPI and offscreen pixel readback, without XR.
#include "../src/NativeVrsPass.cpp"
#include <d3dcompiler.h>
#include <cassert>
#include <string_view>

namespace {
using nativevrs::GBuffer;
using nativevrs::Size;
constexpr unsigned Width = 256, Height = 256;
constexpr Size Eye{Width, Height};
ComPtr<ID3D11Device> fixtureDevice;
ComPtr<ID3D11DeviceContext> fixtureContext;

ComPtr<ID3D11Texture2D> Texture(Size size, unsigned slices, bool readback = false) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.ArraySize = slices;
    desc.SampleDesc.Count = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (readback) {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    } else {
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    }
    ComPtr<ID3D11Texture2D> texture;
    assert(SUCCEEDED(fixtureDevice->CreateTexture2D(&desc, nullptr, &texture)));
    return texture;
}

struct Targets {
    ComPtr<ID3D11Texture2D> textures[3];
    ComPtr<ID3D11RenderTargetView> views[3];

    Targets(Size size, unsigned layers, unsigned firstSlice = 0) {
        D3D11_RENDER_TARGET_VIEW_DESC view{DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D};
        if (layers) {
            view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            view.Texture2DArray = {0, firstSlice, layers};
        }
        for (size_t i = 0; i < ARRAYSIZE(textures); ++i) {
            textures[i] = Texture(size, std::max(1u, layers + firstSlice));
            assert(SUCCEEDED(fixtureDevice->CreateRenderTargetView(textures[i].Get(), &view, &views[i])));
        }
    }

    void Bind(Size viewport, UINT count = 3) const {
        ID3D11RenderTargetView* raw[]{views[0].Get(), views[1].Get(), views[2].Get()};
        fixtureContext->OMSetRenderTargets(count, raw, nullptr);
        const D3D11_VIEWPORT rect{0, 0, float(viewport.width), float(viewport.height), 0, 1};
        fixtureContext->RSSetViewports(1, &rect);
    }
};

void CheckLayouts() {
    constexpr Size padded{272, 288};
    for (unsigned layers = 0; layers <= nativevrs::MaxArrayLayers; ++layers) {
        Targets geometry(padded, layers);
        GBuffer buffer;
        geometry.Bind(Eye);
        assert(nativevrs::ReadGBuffer(fixtureContext.Get(), buffer));
        assert(buffer.target == padded && buffer.viewport == Eye && buffer.arrayLayers == layers);
        geometry.Bind(padded);
        assert(nativevrs::ReadGBuffer(fixtureContext.Get(), buffer) && buffer.viewport == padded);
        geometry.Bind({Width / 2, Height / 2});
        assert(!nativevrs::ReadGBuffer(fixtureContext.Get(), buffer));
        geometry.Bind(Eye, 2);
        assert(!nativevrs::ReadGBuffer(fixtureContext.Get(), buffer));
    }
    Targets offsetLayer(Eye, 1, 1);
    offsetLayer.Bind(Eye);
    GBuffer buffer;
    assert(!nativevrs::ReadGBuffer(fixtureContext.Get(), buffer));
}

ComPtr<ID3DBlob> Compile(const char* source, const char* profile) {
    ComPtr<ID3DBlob> blob, error;
    const auto result = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr,
                                  "main", profile, 0, 0, &blob, &error);
    if (error)
        std::fprintf(stderr, "%s", static_cast<const char*>(error->GetBufferPointer()));
    assert(SUCCEEDED(result));
    return blob;
}

void SetShaders() {
    const auto vs = Compile(R"(
        float4 main(uint id : SV_VertexID) : SV_Position {
            float2 uv = float2((id << 1) & 2, id & 2);
            return float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
        })", "vs_5_0");
    const auto ps = Compile(R"(
        struct GBuffer { float4 a : SV_Target0; float4 b : SV_Target1; float4 c : SV_Target2; };
        GBuffer main(float4 p : SV_Position) {
            GBuffer o;
            o.a = float4(frac(floor(p.x) / 16), frac(floor(p.y) / 16), 0.5, 1);
            o.b = o.c = o.a;
            return o;
        })", "ps_5_0");
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    assert(SUCCEEDED(fixtureDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex)));
    assert(SUCCEEDED(fixtureDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel)));
    D3D11_RASTERIZER_DESC desc{};
    desc.FillMode = D3D11_FILL_SOLID;
    desc.CullMode = D3D11_CULL_NONE;
    desc.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    assert(SUCCEEDED(fixtureDevice->CreateRasterizerState(&desc, &raster)));
    fixtureContext->VSSetShader(vertex.Get(), nullptr, 0);
    fixtureContext->PSSetShader(pixel.Get(), nullptr, 0);
    fixtureContext->RSSetState(raster.Get());
    fixtureContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

std::vector<uint32_t> Read(ID3D11Texture2D* target, ID3D11Texture2D* readback) {
    fixtureContext->CopySubresourceRegion(readback, 0, 0, 0, 0, target, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    assert(SUCCEEDED(fixtureContext->Map(readback, 0, D3D11_MAP_READ, 0, &mapped)));
    std::vector<uint32_t> image(Width * Height);
    for (unsigned row = 0; row < Height; ++row)
        std::memcpy(image.data() + row * Width, static_cast<const char*>(mapped.pData) + row * mapped.RowPitch,
                    Width * sizeof(image[0]));
    fixtureContext->Unmap(readback, 0);
    return image;
}

void CheckGpu() {
    SetShaders();
    const auto readback = Texture(Eye, 1, true);
    for (unsigned layers = 0; layers <= nativevrs::MaxArrayLayers; ++layers) {
        Targets geometry(Eye, layers);
        geometry.Bind(Eye);
        fixtureContext->Draw(3, 0);
        const auto baseline = Read(geometry.textures[0].Get(), readback.Get());
        const auto center = Height / 2 * Width + Width / 2;
        assert(baseline[center] != 0);

        nativevrs::requested.store(true);
        for (unsigned eye = 0; eye < 2; ++eye) {
            const int event = vrsmask::EventId(eye, -.8f, .8f, .8f, -.8f);
            nativevrs::BeginPass(event);
            assert(nativevrs::bound);
            fixtureContext->Draw(3, 0);
            nativevrs::EndPass(0);
            assert(!nativevrs::bound);
            const auto coarse = Read(geometry.textures[0].Get(), readback.Get());
            unsigned changed{};
            for (size_t i = 0; i < coarse.size(); ++i)
                changed += coarse[i] != baseline[i];
            std::printf("GPU arrayLayers=%u eye=%u changedPixels=%u\n", layers, eye, changed);
            assert(changed > 100 && coarse[center] == baseline[center]);

            fixtureContext->Draw(3, 0);
            assert(Read(geometry.textures[0].Get(), readback.Get()) == baseline);
        }
        nativevrs::requested.store(false);
    }
    assert(SUCCEEDED(fixtureDevice->GetDeviceRemovedReason()));
}
}

int main(int argc, char** argv) {
    const bool hardware = argc == 2 && std::string_view(argv[1]) == "--hardware";
    modulePath = std::filesystem::current_path() / L"VrsGBufferTests.exe";
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &fixtureDevice, nullptr, &fixtureContext)));
    assert(nativevrs::PrepareContext(Texture(Eye, 1).Get()));
    CheckLayouts();
    if (hardware)
        CheckGpu();
}
