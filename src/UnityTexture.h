#pragma once
#include "Il2Cpp.h"
#include <d3d11.h>
// Unity 2022.3's generated binding accepts a managed UnityEngine.Texture.
// Newer Unity's *_Injected binding accepts its native cached pointer instead.
// This port deliberately resolves the binding found in the audited 2022 player.
inline ID3D11Texture2D* NativeTexture(void* texture){
    static auto binding=(void*(*)(void*))il::resolve_icall("UnityEngine.Texture::GetNativeTexturePtr");
    if(!binding||!texture){Log("Unity 2022 native texture binding unavailable");return nullptr;}
    return (ID3D11Texture2D*)binding(texture);
}
inline bool NativeTextureAPI(){return il::resolve_icall("UnityEngine.Texture::GetNativeTexturePtr")!=nullptr;}
