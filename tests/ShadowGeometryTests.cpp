#include "StereoCulling.h"
#include "ShadowProperties.h"
#include "StereoWorldCull.h"
#include <array>
#include <cassert>
#include <cstdio>

void CheckWorldCull() {
    using namespace worldcull;
    Parameters left{}, right{}, shared{}, sharedLeft{}, sharedRight{};
    constexpr auto leftCamera = static_cast<uint32_t>(-15822);
    constexpr auto rightCamera = static_cast<uint32_t>(-15830);
    const auto write = [](Parameters& parameters, size_t offset, auto value) {
        std::memcpy(parameters.data() + offset, &value, sizeof(value));
    };
    write(left, PlaneCount, 6u);
    write(left, Options, OcclusionCull | 4u);
    write(left, Mask, 0x12345678u);
    write(left, ViewId, uint64_t{leftCamera});
    write(left, CullMatrix, 0.5f);
    write(left, Origin, 12.0f);
    write(left, CameraId, leftCamera);
    right = left;
    write(right, LodPosition, 12.1f);
    write(right, CullMatrix, -0.5f);
    write(right, Origin, 12.5f);
    write(right, CameraId, rightCamera);
    write(right, ViewId, uint64_t{rightCamera});
    write(shared, PlaneCount, 6u);
    write(shared, CullMatrix, 0.1f);
    write(shared, Origin, 12.25f);
    write(shared, Planes, 0.6f);
    assert(SameFrustum(left.data(), left.data()));
    assert(!SameFrustum(left.data(), right.data()));
    assert(BuildParameters(left.data(), shared, sharedLeft));
    assert(BuildParameters(right.data(), shared, sharedRight));
    assert(Read<uint32_t>(left.data(), Options) & OcclusionCull);
    assert(Read<uint32_t>(sharedLeft.data(), Options) == 4);
    assert(SameFrustum(sharedLeft.data(), shared.data()) && SameFrustum(sharedRight.data(), shared.data()));
    assert(Read<float>(sharedLeft.data(), Origin) == 12.25f);
    assert(Read<uint32_t>(sharedLeft.data(), Mask) == 0x12345678u);
    assert(Read<uint32_t>(sharedLeft.data(), CameraId) == leftCamera);
    assert(Read<uint32_t>(sharedRight.data(), CameraId) == rightCamera);
    assert(Read<uint64_t>(sharedLeft.data(), ViewId) == leftCamera);
    assert(Read<uint64_t>(sharedRight.data(), ViewId) == rightCamera);

    int nativeContext{}, otherContext{}, visibility{}, allocation{};
    const Results result{&visibility, &allocation};
    FrameResult cache;
    assert(!cache.Reuse(1, &nativeContext, sharedRight));
    cache.Record(0, &nativeContext, sharedLeft, result);
    auto* reused = cache.Reuse(1, &nativeContext, sharedRight);
    assert(reused && *reused == result);
    assert(!cache.Reuse(0, &nativeContext, sharedLeft));
    assert(!cache.Reuse(1, &otherContext, sharedRight));
    write(sharedRight, ViewId, uint64_t{leftCamera});
    assert(cache.Reuse(1, &nativeContext, sharedRight));
    write(sharedRight, ViewId, uint64_t{1} << 32 | rightCamera);
    assert(!cache.Reuse(1, &nativeContext, sharedRight));
    assert(BuildParameters(right.data(), shared, sharedRight));
    write(sharedRight, SceneMask, uint64_t{1});
    assert(!cache.Reuse(1, &nativeContext, sharedRight));
    assert(BuildParameters(right.data(), shared, sharedRight));
    write(sharedRight, LayerDistances, 50.0f);
    assert(!cache.Reuse(1, &nativeContext, sharedRight));
    assert(BuildParameters(right.data(), shared, sharedRight));
    write(sharedRight, shadowcull::PropertyOffset + 624, 1u);
    assert(!cache.Reuse(1, &nativeContext, sharedRight));
    cache.Reset();
    cache.Record(0, &nativeContext, sharedLeft, Results{&visibility, nullptr});
    assert(!cache.Reuse(1, &nativeContext, sharedLeft));
    write(right, PlaneCount, 7u);
    assert(!BuildParameters(right.data(), shared, sharedRight));
    write(right, PlaneCount, 6u);
    write(right, Options, Stereo);
    assert(!BuildParameters(right.data(), shared, sharedRight));
}

int main(){
    CheckWorldCull();
    std::array<uint8_t,shadowcull::ParameterSize> original{},common{},destination{};for(size_t i=0;i<original.size();++i){original[i]=(uint8_t)(i*31+7);common[i]=(uint8_t)(i*13+3);}destination=original;
    assert(shadowcull::CopyGeometry(destination.data(),destination.size(),common.data(),common.size()));
    for(size_t i=0;i<destination.size();++i){size_t p=i-shadowcull::PropertyOffset;bool geometry=i>=shadowcull::PropertyOffset&&i<shadowcull::PropertyOffset+shadowcull::PropertySize;bool identity=(p>=624&&p<628)||(p>=968&&p<984);assert(destination[i]==(geometry&&!identity?common[i]:original[i]));}
    destination=original;assert(!shadowcull::CopyGeometry(destination.data(),destination.size()-8,common.data(),common.size()));assert(destination==original);
    for(float cant:{0.f,.04f})for(float separation:{.064f,.1f}){
        Quat yaw{0,std::sin(.3f),0,std::cos(.3f)},pitch{std::sin(.15f),0,0,std::cos(.15f)};Quat base=Mul(yaw,pitch);Vec3 center{-4.16f,-8.48f,164.13f};Vec3 positions[2]{center+Rotate(base,{-.5f*separation,0,0}),center+Rotate(base,{.5f*separation,0,0})};Quat rotations[2]{Mul(base,{0,std::sin(-cant*.5f),0,std::cos(cant*.5f)}),Mul(base,{0,std::sin(cant*.5f),0,std::cos(cant*.5f)})};float fovs[2][4]{{-.85f,.65f,.8f,-.7f},{-.65f,.85f,.8f,-.7f}};
        auto shared=stereocull::Build(positions,rotations,fovs,.03f,2600.f);assert(shared.valid);
        for(int eye=0;eye<2;++eye)for(float depth:{.03f,2600.f})for(int corner=0;corner<4;++corner){auto ray=Vec3{std::tan(fovs[eye][corner&1])*depth,std::tan(fovs[eye][corner&2?2:3])*depth,depth};auto world=positions[eye]+Rotate(rotations[eye],ray);float v[4]{world.x,world.y,world.z,1},clip[4]{};for(int r=0;r<4;++r)for(int c=0;c<4;++c)clip[r]+=shared.matrix.m[c*4+r]*v[c];assert(clip[3]>0);assert(std::abs(clip[0]/clip[3])<=1.002f&&std::abs(clip[1]/clip[3])<=1.002f);assert(clip[2]/clip[3]>=-1.002f&&clip[2]/clip[3]<=1.002f);}
    }
    puts("Shared frustum contains both eye frusta; eye identity, filters and unrelated culling data are preserved; wrong layouts rejected.");
}
