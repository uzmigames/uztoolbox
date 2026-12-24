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

## Lua 5.4.9

- Upstream: https://www.lua.org/ftp/lua-5.4.9.tar.gz, SHA-256 `2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6`
- License: MIT, `Copyright (C) 1994-2026 Lua.org, PUC-Rio`; full text at the end of `lua/lua.h`.
- Unmodified files of its `src/`, fetched on 2026-12-24, without the programs (`lua.c`, `luac.c`) and without what reaches the computer: `linit.c`,
  `liolib.c`, `loslib.c`, `loadlib.c`, `ldblib.c`. `src/play.cpp` runs the controller of the players with it. Stored without line-ending conversion:

- `lua/lapi.c` `cd369dc6900a7696ca55ccbd4f50eadfa799b975f34b7afe450e1b859517a56e`
- `lua/lapi.h` `9522209670086adfbb11379416078a7f4dafe154043e320cd435fa1811aaabfb`
- `lua/lauxlib.c` `257c287ed4964ec8bb07fe0a1fd1b52b712e4bccd6c889db62f84abb905d6996`
- `lua/lauxlib.h` `2d9e18e577a6062646268e7f7228264c28bd9b972c186e1af81b8357179c0ab4`
- `lua/lbaselib.c` `5dc9a64468c1ac31e59066c7d3597eeb8ea4ac8fc19a257a74c431624300b487`
- `lua/lcode.c` `2cf13c7f8205e9f07c2ccf1fedc3f0f0a05d238c194b176c72cc22b2cc96210e`
- `lua/lcode.h` `c5ad73fb12fd3e9f6b6a5f37fea5b60e4c09f8a262e9ac3ca85e8e047f745cea`
- `lua/lcorolib.c` `5408ccec737678d045d421f84a56e1ce03192a42c55440ffef07bec356aaec89`
- `lua/lctype.c` `3e21ae6a8faab3ed470ae0de19360da6b4e21a0a0f8572f502f7e13d590186f8`
- `lua/lctype.h` `c800311872ecba642f6d013b290eda83ba6cd8df8061e25cdca1dd4adcbed8b5`
- `lua/ldebug.c` `06d065d1f26c29546cc74b61a50267cb70567ae538691f190bf15ca5cd29d308`
- `lua/ldebug.h` `b0fd38f6461251ec481cf5633d622569cef939067e37cac23331d9f96b601702`
- `lua/ldo.c` `af1522801876fe267bf2f892caa24209c395459331ac9a1fdf7ad3ed82402a6c`
- `lua/ldo.h` `a577744f7c773bd91263540a1effefe75d3dfbfc8a9874349844f9a1ddae8d52`
- `lua/ldump.c` `3c05402c5e282e06c2218f2469b1f38e1b84c783b9387aec7740c60b287d82c9`
- `lua/lfunc.c` `38809428b76fafa79db9f65b7248cc0c02c9b696e7410fc4ab1699940768f1b2`
- `lua/lfunc.h` `81dc02d55ae8000461ab90bb9689d2600ba51f2ea9ac9fb019386995c07e3e4a`
- `lua/lgc.c` `caa4df2eccfae0899686d1aed3f2bad91184de3bd12176fdfead91147f704e0b`
- `lua/lgc.h` `c83d3b8e31345c0aacd37442954a7f2434312ee48f98a8b9ae4fc8aad26d0c99`
- `lua/ljumptab.h` `6c3e9858b9dad03ccd61445ab0bff0eb6ddfa5e731e044f93350fe6c6b2ad8d5`
- `lua/llex.c` `5cfbaabf3dc0d75835aaafc37fcd87a92f3dba451e002732747b602fda122958`
- `lua/llex.h` `5ce0302528260ed6a40ec3ebf5e27d3bc108242d9dca57e8cdbe80fe34e13410`
- `lua/llimits.h` `d588bdac3c8e1adc88df3dc92c950a1bfa29663d15f9221f58e2aa553b05a422`
- `lua/lmathlib.c` `da5c7d74cffce22f0a9eb468e6e7e80b543ea6bec5c21aefb8cf285a3556722a`
- `lua/lmem.c` `6154c2865bec97e61a92d8284be7e8ba21818f6edc95f5d72adb5dcf3e9532ca`
- `lua/lmem.h` `8318a170a1d4bf21c3cb4deb1f8661f1dc7cf4eb688e4ec9a1e7ea16bfc3b5cf`
- `lua/lobject.c` `7a9748e38c52e45bc468cae74ccea08b98f8c53a523c1b0f9a117e5cf162c921`
- `lua/lobject.h` `8539beae7dd9a08efc09b04d64c09663e9afc0f2ad342abc612bb000c0c9be70`
- `lua/lopcodes.c` `bdc9d39fd8bf1a350c0249f726c5f61bef64b122b93a0fbc172b0328dc01f594`
- `lua/lopcodes.h` `b3f511933be3039a4b92ba79601b2e5daf75b34f268bfc757adf3e24ea4f1ec9`
- `lua/lopnames.h` `fbdbebc96b136efc6165cba1ac2b311b0c52413aaef59ae9ec750748f13c9e9a`
- `lua/lparser.c` `e24f9e869afd690749404b3075fd82efaf3af882a13a131b612c6ff28e052a8c`
- `lua/lparser.h` `68c34ef2d6e5a227f7cff18436a42c6739b1470ce12f059f168d9bb69fc8d49c`
- `lua/lprefix.h` `626785d4eda75e9435f0ac21a780ae3b11f8b27dc36934e637a5c2305f906531`
- `lua/lstate.c` `e5f3b17104f6764bad609d18ce8f3008a87731491a41cb78b79aed78777c21d8`
- `lua/lstate.h` `8816454aa1df7c6cb1bc6366ca163b575e259e36497b75db354c572a81836cee`
- `lua/lstring.c` `b6162f3a65735a902911ffafcafe1db0994c3b0df441581dcbb04dca6bc0b71d`
- `lua/lstring.h` `a8cb0d737276f6a41071a0776ee1d8aa13cf02fa7c79ea096d202b14ea792e31`
- `lua/lstrlib.c` `d386f8bbb75d5ef7b04c8ca9e747ff256525a9546bb6ff01c788b912b6995aa6`
- `lua/ltable.c` `27a711276b1e22aaea3b9182e2d17693f598cfe9bc7fd203c05d400df6673853`
- `lua/ltable.h` `1c8736b87aa408ef2afebfe693f46ae5424d658d798fb2a8a88b6868cf5569b5`
- `lua/ltablib.c` `3d430a6f9cde66d0b791444c6164e7559ccf62b7cdc3a6325882408c6806e26c`
- `lua/ltm.c` `7cbe645ed7e1161d31eb32ea467d8220b592c0acfa6107f0194487f0ddbf954b`
- `lua/ltm.h` `5b2f6e59951edeef6e71bebe5ac4351f4b3602ee0461729308b80dcee8cea910`
- `lua/lua.h` `06138352a12f0710bc214eb3a2e134889979cadc9a7a761a4e43dafa926419af`
- `lua/luaconf.h` `af243c94bee6d2601383e8b65ed66a0d1b4ab3b7418ff903fcd0679912160e3a`
- `lua/lualib.h` `4ea0f67d3e467f5d6a327616e22a3c2da8e03d47a3c3660916275f2842f521ea`
- `lua/lundump.c` `7f7b078026e162161d402feba73a69cbe66a98558ec0745a445a595f42eac688`
- `lua/lundump.h` `1137c0c9d8654ce223374d21c52a599fd1cc1ccb869801f87a27238a7bf55e8e`
- `lua/lutf8lib.c` `441251bdf176e066e60a36735594f0cb92c067143fed32e373949bdb65a52866`
- `lua/lvm.c` `7df5095ee2f6c88162d3536afb1fa04527b98fa3265cb579fc9aa6dcf05606de`
- `lua/lvm.h` `aba601b887236d5e135392e0c49370df3b5a9ac5c66ab2d44156b3244f2dcef3`
- `lua/lzio.c` `fba61ceeeb257a3fe5f63310f21e14fc26c4be647583dcf8e74cbc7fb7e43e8a`
- `lua/lzio.h` `9673f62eac2d0fe3010f9d23148be7b8113319fdf4c4490015cd9feae2ecaad4`

## Why they are here

They are kept here and not in `third_party` because that folder is the package list (SBOM) of `UzAsset3D.exe`, which
does not contain them. UzCatalog takes cgltf and nlohmann/json from there. UzCatalog is an internal tool; if it is ever given
to somebody outside, the MIT notices above go with it.
