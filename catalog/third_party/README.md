# Third-party source of UzCatalog

## Dear ImGui 1.93.1

- Upstream: https://github.com/ocornut/imgui/tree/v1.93.1
- License: MIT, `Copyright (c) 2014-2026 Omar Cornut`; full text in `imgui/LICENSE.txt`.
- Unmodified files of the tag, fetched from `raw.githubusercontent.com/ocornut/imgui/v1.93.1/` on 2026-12-22: the core, the
  Win32 and Direct3D 11 backends. Stored without line-ending conversion (`.gitattributes`), so the SHA-256 holds in every
  checkout:

- `imgui/LICENSE.txt` `173506a2d6f7fb67990d257fb2507f188690eca39060c39469ae7bef43aae2a3`
- `imgui/imconfig.h` `fa91f606da783669ffd485f3f9e0cd0d92cddeac459efce4c2b9327cce7a3233`
- `imgui/imgui.cpp` `fbfc418629d5e86a9df96aa8dba9a98cd19361d3eb8bce08f5f783b1217c60fe`
- `imgui/imgui.h` `0c3429ce2ed7a6768c36c03dcae7cac64b4ec76a3fcdfacf804e8f5ae2bec423`
- `imgui/imgui_draw.cpp` `ddf314f4c712b3cde04d717271d537673b7d1410ff0fb9964deea046aac7c9bb`
- `imgui/imgui_impl_dx11.cpp` `ee561259e75ca08c4fcb109db05ba2ef98979175ec1bb7688078a9dfabf3e977`
- `imgui/imgui_impl_dx11.h` `393acaa0fd95acb8c2431a17d6e952fc07ba29344074855aea5679ef3dd5d604`
- `imgui/imgui_impl_win32.cpp` `6a602ce28470bb209636c40633156e63a530acd49f137819d837d80688d52df6`
- `imgui/imgui_impl_win32.h` `2736595b8de1e56871661d5d9b96deec567d35521746fbe2ade8f0543acdfd2b`
- `imgui/imgui_internal.h` `83f5a016a7bfaf4352bcba31bc18fac6cf07027aeaf2c5e13258de519158a00a`
- `imgui/imgui_tables.cpp` `21dee187d607398542836721836271ddd94622a49318a272f278caa85db92634`
- `imgui/imgui_widgets.cpp` `e6b16f4bfaa4c50337d22c20435bed2da52df506429b4223d48c7a1e92277982`
- `imgui/imstb_rectpack.h` `c2fd035bb5579aaaaf8481501ade939020234426474717c02841729b43fa88ff`
- `imgui/imstb_textedit.h` `1596ceb3f28e83dbfe690e4bf525e2a77abde8002fae2eb15508c37a8583fca7`
- `imgui/imstb_truetype.h` `e5d9abe6e4b99ac827d4830330014d766d0cdd85c5b206284a9920ebe7132f8f`

## AMD FidelityFX Super Resolution 1 (FSR 1)

- Upstream: https://github.com/GPUOpen-Effects/FidelityFX-FSR, commit `a21ffb8f6c13233ba336352bdff293894c706575`
- License: MIT, `Copyright (c) 2021 Advanced Micro Devices, Inc.`; full text in `fsr1/license.txt`.
- Unmodified files, fetched from `raw.githubusercontent.com/GPUOpen-Effects/FidelityFX-FSR/master/` on 2026-12-23: the two
  headers with the passes EASU (enlarge) and RCAS (sharpen). `src/fsr.hlsl` calls them. Stored without line-ending conversion:

- `fsr1/ffx_a.h` `f60e2722fcd13989523b9164d776ab382b3692791767f3bf8bb19967f763f3fb`
- `fsr1/ffx_fsr1.h` `93c3922362ea7fc99cbcc698ca30c98de4f8c246d1fbb0b09e015ddef38ce3a5`
- `fsr1/license.txt` `db089274ce766da70f5b7d791029c3486f9f9e27c8c79c652689603d3192e802`

## Why they are here

They are kept here and not in `third_party` because that folder is the package list (SBOM) of `UzAsset3D.exe`, which
does not contain them. UzCatalog takes cgltf and nlohmann/json from there. UzCatalog is an internal tool; if it is ever given
to somebody outside, the four MIT notices go with it.
