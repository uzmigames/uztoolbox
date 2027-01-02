# UzCatalog: the native results viewer. A project of its own, so building it never reconfigures the UzAsset3D build trees
# that other work uses; it shares the pinned cgltf and nlohmann/json of third_party. From the repository root:
#   cmake -S catalog -B out/catalog
#   cmake --build out/catalog --config Release --parallel 4
#   ctest --test-dir out/catalog -C Release --output-on-failure
# On Linux the drawing goes through src/rhi/vulkan, and the first line also names the shader compiler of Direct3D,
# as its release or the Vulkan SDK unpacks it: -DCMAKE_BUILD_TYPE=Release -DDXC_ROOT=/path/to/dxc
# The window, the pads and the sound come from SDL 3.2 or later and the fonts from Fontconfig: the packages libsdl3-dev and
# libfontconfig-dev of Debian and Ubuntu.
cmake_minimum_required(VERSION 3.24)
project(UzCatalog VERSION 1.0.0 LANGUAGES C CXX)
if(NOT MSVC AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "UzCatalog requires the MSVC toolchain on Windows, or Linux.")
endif()
if(NOT MSVC AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# A Release has its symbols beside it (UzCatalog.pdb, on Linux UzCatalog.debug), so that the log of a fall names functions and lines; the code is the same as without them.
if(MSVC)
    add_compile_options("$<$<CONFIG:Release>:/Zi>")
    add_link_options("$<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF;/INCREMENTAL:NO>")
else()
    add_compile_options("$<$<CONFIG:Release>:-g1>")
    add_link_options(-Wl,--build-id)
endif()

# Shaders become headers at build time: nothing to compile, or to miss, when the program starts.
if(WIN32)
    file(TO_CMAKE_PATH "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin" KITS)
    find_program(FXC fxc REQUIRED HINTS "${KITS}/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64" "${KITS}/10.0.26100.0/x64" "${KITS}/10.0.22621.0/x64")
    find_program(DXC dxc REQUIRED HINTS "${KITS}/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64" "${KITS}/10.0.26100.0/x64" "${KITS}/10.0.22621.0/x64" NO_DEFAULT_PATH)   # the one of the Windows SDK, that signs what it makes
else()   # takes the arguments of dxc, and what comes out is SPIR-V
    find_path(DXC_INCLUDE dxc/dxcapi.h REQUIRED HINTS "${DXC_ROOT}/include" "$ENV{DXC_ROOT}/include" "$ENV{VULKAN_SDK}/include")
    find_library(DXC_LIBRARY dxcompiler REQUIRED HINTS "${DXC_ROOT}/lib" "$ENV{DXC_ROOT}/lib" "$ENV{VULKAN_SDK}/lib")
    add_executable(shader_header src/rhi/vulkan/shader_header.cpp)
    target_include_directories(shader_header SYSTEM PRIVATE "${DXC_INCLUDE}")
    target_link_libraries(shader_header PRIVATE "${DXC_LIBRARY}")
    set(DXC "$<TARGET_FILE:shader_header>")
    set(DXC_READS shader_header)   # with the numbers of semantics.hpp in it: a shader with the old numbers reads what belongs to another
endif()
set(SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
file(MAKE_DIRECTORY "${SHADER_DIR}")
set(SHADER_HEADERS)
# Every entry of a file twice: Shader Model 5.0 for Direct3D 11, and 6.6 for Direct3D 12, the one UzEngine compiles for (bindless.hlsli). <Entry>.hpp has both, as shader_<Entry>. For Vulkan only the second.
function(shaders file)
    cmake_parse_arguments(PARSE_ARGV 1 S "" "" "READS;ENTRIES")
    foreach(entry ${S_ENTRIES})
        string(SUBSTRING ${entry} 0 1 stage)
        string(TOLOWER ${stage} stage)
        set(out "${SHADER_DIR}/${entry}")
        set(wx -WX)
        if(file STREQUAL "fsr.hlsl")
            set(wx)
        endif()
        if(WIN32)
            add_custom_command(OUTPUT "${out}.h"
                COMMAND "${FXC}" /nologo ${wx} /O3 /T ${stage}s_5_0 /E ${entry} /Vn g_${entry} /Fh "${out}.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}"
                DEPENDS src/${file} src/bindless.hlsli ${S_READS} VERBATIM)
            set(old "#include \"${entry}.h\"\n")
            set(old_code "g_${entry}, sizeof g_${entry}")
            set(for_dxc -nologo -O3 -HV 2018 -Qstrip_debug)
            list(APPEND SHADER_HEADERS "${out}.h")
        else()
            set(old)
            set(old_code "nullptr, 0")
            set(for_dxc)
        endif()
        add_custom_command(OUTPUT "${out}_6.h"
            COMMAND "${DXC}" ${for_dxc} ${wx} -D UZ_BINDLESS -T ${stage}s_6_6 -E ${entry} -Vn g6_${entry} -Fh "${out}_6.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}"
            DEPENDS src/${file} src/bindless.hlsli ${S_READS} ${DXC_READS} VERBATIM)
        file(CONFIGURE OUTPUT "${out}.hpp" CONTENT "#pragma once\n#include \"gpu.hpp\"\nusing BYTE = unsigned char;\n@old@#include \"@entry@_6.h\"\ninline constexpr catalog::gpu::Code shader_@entry@{@old_code@, g6_@entry@, sizeof g6_@entry@};\n" @ONLY)
        list(APPEND SHADER_HEADERS "${out}_6.h")
    endforeach()
    set(SHADER_HEADERS ${SHADER_HEADERS} PARENT_SCOPE)
endfunction()
shaders(shaders.hlsl READS src/relief.hlsli src/tiling.hlsli src/hue.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES VSLit VSDepth VSScreen VSFloor VSLine VSUv VSPicture
    PSLit PSLitRelief PSCloth PSCutout PSContact PSMomentsV PSMomentsH PSBlur PSFloor PSLine PSPicture PSPictureUi PSDepth PSUnder PSSpread PSStudio PSPortrait PSPortraitShares PSFade)
shaders(many.hlsl READS src/shaders.hlsl src/relief.hlsli src/tiling.hlsli src/hue.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES PSMany PSManyCloth PSManyUnder PSManyTorn PSManyCut PSManyRelief PSManyReliefCut)
shaders(dots.hlsl READS src/many.hlsl src/shaders.hlsl src/relief.hlsli src/tiling.hlsli src/hue.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES PSDot PSDotsMoving PSDotsStill VSPlace)
shaders(stage.hlsl ENTRIES VSSet PSSet PSSetCut VSWhole PSLens PSBright PSHalve PSDouble PSFinish VSCast VSCastCut PSCastCut PSOpen CSGather CSBounce CSForget CSSoak PSRound PSSmaller PSRough PSPick PSAir)
shaders(render.hlsl READS src/shaders.hlsl src/relief.hlsli src/tiling.hlsli src/hue.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli src/leaf.hlsli
    ENTRIES VSDay VSGround VSGrass VSSky PSDayCut PSDay PSDayRelief PSDayReliefCut PSGround PSGrass PSSky PSAverage PSGlare PSGlareWide PSDevelop)
shaders(arena.hlsl READS src/skin.hlsli src/hue.hlsli ENTRIES VSWorld VSWorldShadow VSBody VSBodyShadow VSAll PSWorld PSBody PSBehind PSNear PSShow VSFigureShadow PSFigureShadow PSFigure)
shaders(photo.hlsl READS src/shaders.hlsl src/relief.hlsli src/tiling.hlsli src/hue.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES VSPlant VSEarth VSBehind HSEarth DSEarth PSCut PSCutOne PSLeaf PSHard PSEarth PSClouds PSPanorama
    PSSides PSBeams PSCount PSGather PSBloom PSBloomWide PSFilm CSMatter CSShine CSFollow)
shaders(fsr.hlsl READS third_party/fsr1/ffx_a.h third_party/fsr1/ffx_fsr1.h ENTRIES PSEasu PSRcas)
shaders(ui.hlsl ENTRIES VSUi PSUi PSSmallerLevel)
shaders(person.hlsl ENTRIES VSPerson PSPerson)
shaders(vfx.hlsl ENTRIES VSVfx PSVfxDepth PSVfxPicture PSVfxFar PSVfxStudio PSVfxLight PSVfxRoom PSVfxFilm)
shaders(hologram.hlsl ENTRIES VSHoloBody VSHoloStrand VSHoloPoint VSHoloMote VSHoloScreen PSHoloBody PSHoloStrand PSHoloPoint PSHoloScene PSHoloDown PSHoloUp PSHoloFinal)
file(GLOB SHADER_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hlsl" "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hlsli")
add_custom_command(OUTPUT "${SHADER_DIR}/semantics.checked"
    COMMAND "${CMAKE_COMMAND}" -D "DIR=${CMAKE_CURRENT_SOURCE_DIR}/src" -D "STAMP=${SHADER_DIR}/semantics.checked" -P "${CMAKE_CURRENT_SOURCE_DIR}/check_semantics.cmake"
    DEPENDS ${SHADER_FILES} src/rhi/vulkan/semantics.hpp check_semantics.cmake VERBATIM)
list(APPEND SHADER_HEADERS "${SHADER_DIR}/semantics.checked")

if(NOT WIN32)
    find_package(SDL3 3.2 REQUIRED CONFIG)
    find_package(Fontconfig REQUIRED)
    find_package(Threads REQUIRED)
    add_library(catalog_vulkan STATIC src/rhi/vulkan/device.cpp src/rhi/vulkan/memory.cpp third_party/volk/volk.c)
    target_include_directories(catalog_vulkan SYSTEM PRIVATE third_party/vulkan third_party/volk third_party/vma)
    target_compile_definitions(catalog_vulkan PRIVATE VK_NO_PROTOTYPES)
    set_source_files_properties(src/rhi/vulkan/memory.cpp third_party/volk/volk.c PROPERTIES COMPILE_OPTIONS -w)
    target_link_libraries(catalog_vulkan PUBLIC SDL3::SDL3 PRIVATE ${CMAKE_DL_LIBS})
endif()

set(IMGUI third_party/imgui)
add_library(catalog_imgui STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    $<IF:$<BOOL:${WIN32}>,${IMGUI}/imgui_impl_win32.cpp,${IMGUI}/imgui_impl_sdl3.cpp>)
target_include_directories(catalog_imgui SYSTEM PUBLIC ${IMGUI})
target_compile_definitions(catalog_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS "ImDrawIdx=unsigned int")
target_compile_options(catalog_imgui PRIVATE $<IF:$<BOOL:${MSVC}>,/W0,-w>)
if(NOT WIN32)
    target_link_libraries(catalog_imgui PUBLIC SDL3::SDL3)
endif()

# Lua as C++: its errors are exceptions then, and pass through our functions without leaving anything behind.
file(GLOB LUA third_party/lua/*.c)
set_source_files_properties(${LUA} PROPERTIES LANGUAGE CXX)
add_library(catalog_lua STATIC ${LUA})
target_include_directories(catalog_lua SYSTEM PUBLIC third_party/lua)
target_compile_options(catalog_lua PRIVATE $<IF:$<BOOL:${MSVC}>,/W0;/TP,-w>)
if(NOT WIN32)
    target_compile_definitions(catalog_lua PRIVATE LUA_USE_POSIX)
endif()

set(MESHOPT ../third_party/meshoptimizer)
if(WIN32)
    set(OF_THE_SYSTEM src/picture.cpp src/rhi/dx11/device.cpp src/rhi/dx12/device.cpp)
else()
    set(OF_THE_SYSTEM src/picture_linux.cpp third_party/wuffs/wuffs-v0.4.c ../third_party/spng/spng.c ../third_party/miniz/miniz.c)
    set_source_files_properties(src/fall.cpp PROPERTIES COMPILE_OPTIONS "-Wno-array-bounds;-fno-devirtualize")   # its tests break the memory and call what has no body, on purpose: --crash-test
    set_source_files_properties(third_party/wuffs/wuffs-v0.4.c ../third_party/spng/spng.c ../third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS -w)
    set_source_files_properties(third_party/wuffs/wuffs-v0.4.c PROPERTIES COMPILE_DEFINITIONS
        "WUFFS_IMPLEMENTATION;WUFFS_CONFIG__MODULES;WUFFS_CONFIG__MODULE__BASE;WUFFS_CONFIG__MODULE__ADLER32;WUFFS_CONFIG__MODULE__CRC32;WUFFS_CONFIG__MODULE__DEFLATE;WUFFS_CONFIG__MODULE__ZLIB;WUFFS_CONFIG__MODULE__PNG;WUFFS_CONFIG__MODULE__JPEG")
endif()
add_custom_target(catalog_version COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" -P "${CMAKE_CURRENT_SOURCE_DIR}/version.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" VERBATIM)
add_library(catalog_core STATIC ${OF_THE_SYSTEM} src/system.cpp src/gpu.cpp src/fall.cpp src/library.cpp src/now.cpp src/model.cpp src/cloth.cpp src/hues.cpp src/tailor.cpp src/renderer.cpp src/renderer_day.cpp src/renderer_studio.cpp src/renderer_dots.cpp src/coarse.cpp src/renderer_photo.cpp src/sound.cpp src/stage.cpp src/live.cpp src/paint_live.cpp src/stage_light.cpp
    src/recorder.cpp src/vfx.cpp src/hologram.cpp src/making.cpp src/arena.cpp src/bench.cpp src/blockout.cpp src/figure.cpp src/arms.cpp src/person.cpp src/carry.cpp src/handover.cpp src/wardrobe.cpp src/garment.cpp src/rein.cpp src/hang.cpp src/motion.cpp src/play.cpp
    ${MESHOPT}/allocator.cpp ${MESHOPT}/simplifier.cpp ${SHADER_HEADERS})
target_include_directories(catalog_core PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(catalog_core SYSTEM PUBLIC ../third_party PRIVATE ${MESHOPT})
if(WIN32)
    target_link_libraries(catalog_core PUBLIC d3d11 d3d12 dxgi windowscodecs ole32 shell32 xaudio2 mfplat mfreadwrite mfuuid dbghelp delayimp PRIVATE catalog_lua)
    target_link_options(catalog_core INTERFACE /DELAYLOAD:dbghelp.dll)   # only the process that reads a fall needs it
else()
    target_include_directories(catalog_core SYSTEM PUBLIC third_party/directxmath PRIVATE third_party/wuffs ../third_party/spng ../third_party/miniz)
    target_compile_definitions(catalog_core PRIVATE SPNG_STATIC SPNG_USE_MINIZ)
    target_link_libraries(catalog_core PUBLIC catalog_vulkan Threads::Threads PRIVATE catalog_lua Fontconfig::Fontconfig)
endif()
add_dependencies(catalog_core catalog_version)

# A creature with its originals in one file. Apart from the rest, so that the program without a window and the tests need no graphics.
set(ZSTD ../third_party/zstd/lib)
file(GLOB ZSTD_SOURCES CONFIGURE_DEPENDS ${ZSTD}/common/*.c ${ZSTD}/compress/*.c ${ZSTD}/decompress/*.c)
add_library(catalog_zstd STATIC ${ZSTD_SOURCES})
target_include_directories(catalog_zstd SYSTEM PUBLIC ${ZSTD})
target_compile_definitions(catalog_zstd PRIVATE ZSTD_DISABLE_ASM)
target_compile_options(catalog_zstd PRIVATE $<IF:$<BOOL:${MSVC}>,/W0,-w>)
add_library(catalog_package STATIC src/package.cpp)
target_include_directories(catalog_package PUBLIC src)
target_include_directories(catalog_package SYSTEM PUBLIC ../third_party)
target_link_libraries(catalog_package PUBLIC catalog_zstd)
add_executable(uzpack src/uzpack.cpp)
target_link_libraries(uzpack PRIVATE catalog_package)
if(WIN32)
    target_link_libraries(catalog_package PUBLIC bcrypt user32)
    target_link_libraries(uzpack PRIVATE shell32)
else()
    target_sources(catalog_package PRIVATE ../src/posix.cpp)
    target_include_directories(catalog_package PRIVATE ../include)
    target_link_libraries(catalog_package PUBLIC Threads::Threads)
endif()

# The assistant: the panel of UzEngine, with thin pieces of the editor round it in host/ (src/agent/ORIGIN.md). Only for Windows.
if(WIN32)
    add_library(catalog_agent STATIC
        src/agent/account_change.cpp
        src/agent/accounts.cpp
        src/agent/accounts_page.cpp
        src/agent/agent_words.cpp
        src/agent/assistant.cpp
        src/agent/assistant_pages.cpp
        src/agent/assistant_view.cpp
        src/agent/claude_link.cpp
        src/agent/composer.cpp
        src/agent/composer_menus.cpp
        src/agent/conversation.cpp
        src/agent/diff.cpp
        src/agent/draw_entries.cpp
        src/agent/draw_markdown.cpp
        src/agent/elsewhere.cpp
        src/agent/history_list.cpp
        src/agent/host/app/app.cpp
        src/agent/host/code/syntax.cpp
        src/agent/host/platform/clipboard.cpp
        src/agent/host/platform/files.cpp
        src/agent/host/platform/host.cpp
        src/agent/host/platform/json_text.cpp
        src/agent/host/platform/png.cpp
        src/agent/host/platform/process.cpp
        src/agent/host/platform/stb.cpp
        src/agent/host/settings/settings.cpp
        src/agent/host/ui/theme.cpp
        src/agent/host/ui/widgets.cpp
        src/agent/markdown.cpp
        src/agent/mentions.cpp
        src/agent/panel.cpp
        src/agent/pictures.cpp
        src/agent/question_box.cpp
        src/agent/say.cpp
        src/agent/text_page.cpp
        src/agent/timeline.cpp
        src/agent/tool_look.cpp
        src/agent/transcripts.cpp
        ${IMGUI}/misc/cpp/imgui_stdlib.cpp)
    set_target_properties(catalog_agent PROPERTIES CXX_STANDARD 23)
    target_include_directories(catalog_agent PUBLIC src src/agent/host)
    target_include_directories(catalog_agent SYSTEM PUBLIC ../third_party ../third_party/nlohmann third_party third_party/stb ${IMGUI}/misc/cpp)
    target_link_libraries(catalog_agent PUBLIC catalog_imgui ole32 user32 shell32 version)
endif()

add_library(catalog_app STATIC src/cloth_motion.cpp src/ui_draw.cpp src/icons.cpp src/app.cpp src/app_ui.cpp src/app_frame.cpp src/app_activity.cpp src/app_aside.cpp src/app_stage.cpp src/app_edit.cpp src/app_render.cpp src/app_vfx.cpp src/app_hologram.cpp src/app_person.cpp src/app_pieces.cpp src/app_hues.cpp src/app_paint.cpp src/app_tryon.cpp src/app_tailor.cpp src/outfit.cpp src/pieces.cpp src/app_record.cpp src/app_package.cpp src/package_desk.cpp src/background.cpp src/hidden_run.cpp src/mounts.cpp src/moves_room.cpp src/game_trace.cpp src/restless.cpp)
target_include_directories(catalog_app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(catalog_app PUBLIC catalog_core catalog_imgui catalog_package)
target_sources(catalog_app PRIVATE src/app_agent.cpp src/app_commands.cpp src/command_pipe.cpp)
if(WIN32)
    target_link_libraries(catalog_app PUBLIC catalog_agent ole32 dwmapi user32 shell32 xinput)
    add_executable(UzCatalog WIN32 src/main.cpp src/UzCatalog.rc src/UzCatalog.manifest)
    target_link_libraries(UzCatalog PRIVATE shell32)
else()
    target_sources(catalog_app PRIVATE src/agent/panel_linux.cpp src/background_linux.cpp src/window_linux.cpp)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/UzCatalog.ico)
    file(READ src/UzCatalog.ico ICON HEX)   # Windows has it as a resource
    string(REGEX REPLACE "(..)" "0x\\1," ICON "${ICON}")
    file(CONFIGURE OUTPUT generated/icon.h CONTENT "constexpr unsigned char kIcon[] = {@ICON@};\n" @ONLY)
    add_executable(UzCatalog src/main.cpp)
endif()
target_link_libraries(UzCatalog PRIVATE catalog_app)
# Linked aside and swapped in at the end: the program can be in use, by a window or by a script, while it is built.
set_target_properties(UzCatalog PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/linked/$<CONFIG>")
if(NOT WIN32)   # its symbols into a file of their own, as Windows has them
    add_custom_command(TARGET UzCatalog POST_BUILD VERBATIM COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug UzCatalog UzCatalog.debug
        COMMAND "${CMAKE_OBJCOPY}" --strip-debug --add-gnu-debuglink=UzCatalog.debug UzCatalog WORKING_DIRECTORY "$<TARGET_FILE_DIR:UzCatalog>")
endif()
add_custom_command(TARGET UzCatalog POST_BUILD VERBATIM COMMAND "${CMAKE_COMMAND}" "-DFROM=$<TARGET_FILE:UzCatalog>"
    "-DTO=${CMAKE_BINARY_DIR}/$<CONFIG>/UzCatalog${CMAKE_EXECUTABLE_SUFFIX}" -P "${CMAKE_CURRENT_SOURCE_DIR}/swap.cmake")

if(MSVC)
    set(WARNINGS /W4 /permissive- /utf-8)
else()
    set(WARNINGS -Wall -Wno-unknown-pragmas -Wno-parentheses -Wno-ignored-attributes -Wno-format-security)
endif()
if(WIN32)
    set(OF_THE_ASSISTANT catalog_agent)
endif()
foreach(t catalog_core catalog_package uzpack catalog_app UzCatalog ${OF_THE_ASSISTANT})
    target_compile_options(${t} PRIVATE ${WARNINGS})
    if(WIN32)
        target_compile_definitions(${t} PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    endif()
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(catalog_tests tests/catalog_tests.cpp)
    target_link_libraries(catalog_tests PRIVATE catalog_app)
    target_compile_options(catalog_tests PRIVATE ${WARNINGS} $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)   # the tests of every room are one file
    add_executable(rein_probe EXCLUDE_FROM_ALL tests/rein_probe.cpp)   # the riding ground without a window, for whoever changes a rein or the clips
    target_link_libraries(rein_probe PRIVATE catalog_core)
    target_compile_options(rein_probe PRIVATE ${WARNINGS})
    add_executable(handover_tests tests/handover_tests.cpp)
    target_link_libraries(handover_tests PRIVATE catalog_core)
    target_compile_options(handover_tests PRIVATE ${WARNINGS})
    add_test(NAME handover_tests COMMAND handover_tests)
    add_executable(rein_tests tests/rein_tests.cpp)
    target_link_libraries(rein_tests PRIVATE catalog_core)
    target_compile_options(rein_tests PRIVATE ${WARNINGS})
    add_test(NAME rein_tests COMMAND rein_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../Races/Animations/Play/horse.glb")
    set_tests_properties(rein_tests PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(package_tests tests/package_tests.cpp)
    target_link_libraries(package_tests PRIVATE catalog_package)
    target_compile_options(package_tests PRIVATE ${WARNINGS})
    add_test(NAME package_tests COMMAND package_tests "${CMAKE_CURRENT_BINARY_DIR}/test-work")
    add_executable(package_window_tests tests/package_window_tests.cpp)
    target_link_libraries(package_window_tests PRIVATE catalog_app)
    target_compile_options(package_window_tests PRIVATE ${WARNINGS})
    add_test(NAME package_window_tests COMMAND package_window_tests "${CMAKE_CURRENT_BINARY_DIR}/window-work")
    if(NOT WIN32)
        add_executable(door_tests tests/door_tests.cpp)   # run as root it also tries the door as another user
        target_include_directories(door_tests PRIVATE src)
        target_compile_options(door_tests PRIVATE ${WARNINGS})
        add_test(NAME door_tests COMMAND door_tests)
    endif()
    # A machine without a graphics card, such as a hosted runner: the software renderer draws, and what needs a card is left out by name.
    option(CATALOG_TESTS_SOFTWARE "Run the tests of the catalogue on the software renderer" OFF)
    set(CATALOG_TESTS_WITHOUT "" CACHE STRING "Tests of the catalogue that are left out, with commas")
    if(WIN32)
        set(BACKENDS d3d11 d3d12)
        set(LONGEST 240)
    else()
        set(BACKENDS vulkan)
        set(LONGEST 5400)   # drawn by the processor where there is no card
    endif()
    set(CATALOG_TESTS_SECONDS ${LONGEST} CACHE STRING "Time limit of the tests of the catalogue on one backend")
    set(more "")
    if(CATALOG_TESTS_SOFTWARE)
        list(APPEND more --software)
    endif()
    set(CATALOG_TESTS_PART "" CACHE STRING "One share of the tests of the catalogue, such as 1/4, for machines that work side by side; empty: all")
    if(CATALOG_TESTS_PART)
        list(APPEND more --part ${CATALOG_TESTS_PART})
    endif()
    if(CATALOG_TESTS_WITHOUT)
        list(APPEND more --without ${CATALOG_TESTS_WITHOUT})
    endif()
    foreach(backend ${BACKENDS})
        add_test(NAME catalog_tests_${backend} COMMAND catalog_tests "${CMAKE_CURRENT_BINARY_DIR}/test-work-${backend}" --backend ${backend} ${more})
        set_tests_properties(catalog_tests_${backend} PROPERTIES TIMEOUT ${CATALOG_TESTS_SECONDS} RUN_SERIAL TRUE FAIL_REGULAR_EXPRESSION "(Direct3D 1[12] (error|warning) [0-9]+|Vulkan (error|warning) )")   # what the debug layer says counts too
    endforeach()
endif()
