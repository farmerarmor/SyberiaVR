# Third-party components

SyberiaVR uses the same-frame stereo architecture and GPU utilities from the AmerzoneVR, Avalon VR, and other VR mods by the author. Syberia's Unity and HDRP bindings were verified against its supported game build.

- [MinHook](https://github.com/TsudaKageyu/minhook) is provided under its BSD license. See [MinHook license](vendor/minhook/LICENSE.txt).
- The static loader comes from [Khronos OpenXR-SDK-Source](https://github.com/KhronosGroup/OpenXR-SDK-Source/tree/c07ad64839653712190e05dbd8cf460e1d239513). See its [license](vendor/openxr/LICENSE) and [copying notices](vendor/openxr/COPYING.adoc).
- [NVIDIA NVAPI](https://github.com/NVIDIA/nvapi) is used for the optional D3D11 variable-rate shading path. See the [license](vendor/nvapi/License.txt) and [upstream revision](vendor/nvapi/UPSTREAM.txt).
- NVIDIA DLSS Super Resolution uses the NVIDIA RTX SDK under its [license](vendor/dlss/LICENSE.txt). The external SDK revision is recorded in [provenance.json](vendor/dlss/provenance.json). The DLSS runtime is included in the release archive.

This software contains source code provided by NVIDIA Corporation.
