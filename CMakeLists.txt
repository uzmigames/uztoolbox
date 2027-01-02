cmake_minimum_required(VERSION 3.24)
project(UzAsset3D VERSION 0.1.0 LANGUAGES C CXX)

if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "The Windows build requires the MSVC toolchain.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "UzAsset3D builds on Windows and Linux only.")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    set(UZASSET_WARNINGS /W4 /permissive- /utf-8)
    set(UZASSET_NO_WARNINGS /W0)
    set(UZASSET_DEFINITIONS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    set(UZASSET_SYSTEM_LIBRARIES bcrypt ws2_32)
else()
    find_package(Threads REQUIRED)
    set(UZASSET_WARNINGS -Wall -Wextra -Wno-missing-field-initializers)
    set(UZASSET_NO_WARNINGS -w)
    set(UZASSET_DEFINITIONS CPPHTTPLIB_SEND_FLAGS=MSG_NOSIGNAL) # a peer that closed is an error, not a SIGPIPE
    set(UZASSET_SYSTEM_LIBRARIES Threads::Threads)
    add_link_options(-static-libstdc++ -static-libgcc) # like the static runtime above: the executable stands alone
    # Release like the documented Windows build, and /fp:precise: a * b + c is never fused, so results match.
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    add_compile_options(-ffp-contract=off)
endif()

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf.h" CGLTF_SOURCE)
string(FIND "${CGLTF_SOURCE}" "/* cgltf is distributed under MIT license:" CGLTF_NOTICE_START)
string(FIND "${CGLTF_SOURCE}" "Copyright (c) 2010 Serge A. Zaitsev" JSMN_NOTICE_START)
if(CGLTF_NOTICE_START LESS 0 OR JSMN_NOTICE_START LESS 0)
    message(FATAL_ERROR "Pinned cgltf license notices could not be located.")
endif()
string(SUBSTRING "${CGLTF_SOURCE}" ${CGLTF_NOTICE_START} -1 CGLTF_NOTICE)
string(SUBSTRING "${CGLTF_SOURCE}" ${JSMN_NOTICE_START} -1 JSMN_TAIL)
string(FIND "${JSMN_TAIL}" "*/" JSMN_NOTICE_END)
string(SUBSTRING "${JSMN_TAIL}" 0 ${JSMN_NOTICE_END} JSMN_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann/LICENSE.MIT" JSON_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/httplib.LICENSE" HTTPLIB_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/meshoptimizer/LICENSE.md" MESHOPTIMIZER_NOTICE)
# Notices embedded in the source of the bake's C libraries: from a start marker to the end of that comment.
function(uzasset_extract_notice file marker out)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${file}" text)
    string(FIND "${text}" "${marker}" start)
    if(start LESS 0)
        message(FATAL_ERROR "Pinned license notice '${marker}' not found in ${file}.")
    endif()
    string(SUBSTRING "${text}" ${start} -1 tail)
    string(FIND "${tail}" "*/" stop)
    string(SUBSTRING "${tail}" 0 ${stop} notice)
    set(${out} "${notice}" PARENT_SCOPE)
endfunction()
uzasset_extract_notice(third_party/mikktspace/mikktspace.h "Copyright (C) 2011 by Morten S. Mikkelsen" MIKKTSPACE_NOTICE)
uzasset_extract_notice(third_party/spng/spng.c "PNG Reference Library License version 2" LIBPNG_NOTICE)
uzasset_extract_notice(third_party/miniz/miniz.c "Copyright 2013-2014 RAD Game Tools and Valve Software" MINIZ_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/spng/LICENSE" SPNG_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xatlas/LICENSE" XATLAS_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xatlas/xatlas.h" XATLAS_HEADER)
string(FIND "${XATLAS_HEADER}" "thekla_atlas" THEKLA_NOTICE_START)
if(THEKLA_NOTICE_START LESS 0)
    message(FATAL_ERROR "Pinned xatlas thekla_atlas notice could not be located.")
endif()
string(SUBSTRING "${XATLAS_HEADER}" ${THEKLA_NOTICE_START} -1 THEKLA_TAIL)
string(FIND "${THEKLA_TAIL}" "*/" THEKLA_NOTICE_END)
string(SUBSTRING "${THEKLA_TAIL}" 0 ${THEKLA_NOTICE_END} THEKLA_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ufbx/LICENSE" UFBX_NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/LICENSE" ZSTD_NOTICE)
configure_file(src/notices.hpp.in generated/uzasset/notices.hpp @ONLY)
include(cmake/sbom.cmake)
uzasset_generate_sbom("${CMAKE_CURRENT_SOURCE_DIR}/third_party/README.md" "${CMAKE_CURRENT_BINARY_DIR}/UzAsset3D.sbom.json")

# Pinned C sources for the bake: MikkTSpace tangents and 16-bit PNG (spng over miniz). Warnings are
# suppressed per file for these third-party sources only.
set(UZASSET_THIRD_PARTY_C third_party/mikktspace/mikktspace.c third_party/spng/spng.c third_party/miniz/miniz.c third_party/ufbx/ufbx.c)
# Zstandard, the decoder alone: a .blend is packed with it.
list(APPEND UZASSET_THIRD_PARTY_C third_party/zstd/lib/common/debug.c third_party/zstd/lib/common/entropy_common.c third_party/zstd/lib/common/error_private.c
    third_party/zstd/lib/common/fse_decompress.c third_party/zstd/lib/common/xxhash.c third_party/zstd/lib/common/zstd_common.c third_party/zstd/lib/decompress/huf_decompress.c
    third_party/zstd/lib/decompress/zstd_ddict.c third_party/zstd/lib/decompress/zstd_decompress.c third_party/zstd/lib/decompress/zstd_decompress_block.c)
add_library(uzasset_third_party STATIC ${UZASSET_THIRD_PARTY_C})
set_source_files_properties(${UZASSET_THIRD_PARTY_C} PROPERTIES COMPILE_OPTIONS "${UZASSET_NO_WARNINGS}")
target_compile_definitions(uzasset_third_party PUBLIC SPNG_STATIC SPNG_USE_MINIZ PRIVATE ZSTD_DISABLE_ASM)
target_include_directories(uzasset_third_party SYSTEM PUBLIC third_party/mikktspace third_party/spng third_party/miniz third_party/ufbx third_party/zstd/lib)

# Pinned xatlas compiles alone with its warnings suppressed; our code keeps /W4.
add_library(uzasset_xatlas OBJECT third_party/xatlas/xatlas.cpp)
target_compile_options(uzasset_xatlas PRIVATE ${UZASSET_NO_WARNINGS})

set(MESHOPTIMIZER_SOURCES third_party/meshoptimizer/allocator.cpp third_party/meshoptimizer/simplifier.cpp)
add_library(uzasset_core STATIC src/uv.cpp src/indexed_mesh.cpp ${MESHOPTIMIZER_SOURCES} $<TARGET_OBJECTS:uzasset_xatlas>)
# One line per native module, so parallel work merges without touching the same line.
target_sources(uzasset_core PRIVATE src/uv_islands.cpp)      # phase21 1.1 UV islands, Jacobian density, padding
target_sources(uzasset_core PRIVATE src/uv_audit.cpp)        # phase31 1.12 the gate of a finished UV
target_sources(uzasset_core PRIVATE src/uv_charts.cpp)       # phase21 1.2-1.3 xatlas charts, UDIM packing
target_sources(uzasset_core PRIVATE src/uv_checker.cpp)      # phase21 1.4 fixed UV checker evidence PNGs
target_sources(uzasset_core PRIVATE src/geometry.cpp)        # phase20 validation, simplify, LOD
target_sources(uzasset_core PRIVATE src/layers.cpp)          # phase20 1.5 layer crossings, silhouette
target_sources(uzasset_core PRIVATE src/clay.cpp)            # clay pictures on the processor
target_sources(uzasset_core PRIVATE src/surface_edit.cpp)    # regions with a soft edge, smoothing inside them
target_sources(uzasset_core PRIVATE src/bending.cpp src/sparse_cholesky.cpp)  # smoothing by a length
target_sources(uzasset_core PRIVATE src/figure_picture.cpp)  # a posed figure from a camera with a lens, on the processor
target_sources(uzasset_core PRIVATE src/surface_lay.cpp)  # one surface laid on another
target_sources(uzasset_core PRIVATE src/fitting.cpp)  # one mesh of a piece of equipment on every body
target_sources(uzasset_core PRIVATE src/surface_footing.cpp)  # where a figure can stand on a piece
target_sources(uzasset_core PRIVATE src/surface_cut.cpp)  # a closed mesh in two closed halves
target_sources(uzasset_core PRIVATE src/surface_grow.cpp)  # a finer surface, a shell with a thickness
target_sources(uzasset_core PRIVATE src/tangent_check.cpp)  # missing and mirrored tangents, corner by corner
target_sources(uzasset_core PRIVATE src/poses.cpp src/triangle_tree.cpp)    # posed parts of many frames and the tree of triangles that follows them
target_sources(uzasset_core PRIVATE src/bake.cpp)            # phase22 normal/AO bake
target_sources(uzasset_core PRIVATE src/skin_trim.cpp)       # phase54 1.8 the bones a worn piece uses
target_sources(uzasset_core PRIVATE src/uv_pack.cpp)         # the UV clusters of several materials and levels on one sheet
target_sources(uzasset_core PRIVATE src/material_merge.cpp)  # several pieces and materials as one
target_sources(uzasset_core PRIVATE src/eye_fit.cpp)         # an eye with a cornea put into a head
target_sources(uzasset_core PRIVATE src/assembly.cpp)        # phase19 1.3 rigid assembly
target_sources(uzasset_core PRIVATE src/rig.cpp)             # phase25 skeleton, weights, contacts
target_sources(uzasset_core PRIVATE src/hair.cpp)            # phase24 curves to cards
target_sources(uzasset_core PRIVATE src/hair_atlas.cpp)      # phase24 strand atlas, card LOD
target_sources(uzasset_core PRIVATE src/gltf_write.cpp)      # phase26 1.3 GLB writer
target_sources(uzasset_core PRIVATE src/delivery.cpp)        # phase26 1.1-1.2 consolidation, delivery textures, sockets, collision, LODs
target_sources(uzasset_core PRIVATE src/production_writer.cpp)   # phase27 native writer (synthetic logs only)
target_sources(uzasset_core PRIVATE src/references.cpp)      # phase19 1.1 reference package readiness
target_sources(uzasset_core PRIVATE src/rom.cpp)             # phase25 1.3 ROM execution
target_sources(uzasset_core PRIVATE src/production_inspect.cpp)  # phase27 read-only production log replay
target_sources(uzasset_core PRIVATE src/uzpainter_client.cpp) # phase23 1.1-1.2 UzPainter public-MCP client
target_sources(uzasset_core PRIVATE src/generation_client.cpp)  # phase19 provider-neutral generation job client
target_sources(uzasset_core PRIVATE src/fbx_scene.cpp src/fbx_write.cpp src/fbx_read.cpp)  # phase31 FBX writer, and ufbx to read it back
target_sources(uzasset_core PRIVATE src/blend_file.cpp src/blend_write.cpp src/blend_normals.cpp)  # phase31 .blend writer, and a reader of its own for the check
if(NOT WIN32)
    target_sources(uzasset_core PRIVATE src/posix.cpp)       # SHA-256 and file publication without BCrypt and Win32
endif()
target_sources(uzasset_core PRIVATE src/blend_read.cpp)       # a .blend as a scene, without Blender
target_compile_features(uzasset_core PUBLIC cxx_std_20)
target_include_directories(uzasset_core PUBLIC include)
target_include_directories(uzasset_core SYSTEM PRIVATE third_party third_party/meshoptimizer third_party/xatlas)
target_link_libraries(uzasset_core PUBLIC ${UZASSET_SYSTEM_LIBRARIES} PRIVATE uzasset_third_party)

add_executable(UzAsset3D src/main.cpp src/gltf_import.cpp src/cook_preview.cpp src/cli_support.cpp src/ops_cli.cpp src/operations.cpp)
target_sources(UzAsset3D PRIVATE src/jobs.cpp src/server.cpp src/mcp.cpp src/preview.cpp)
if(WIN32)
    target_sources(UzAsset3D PRIVATE src/workbench.cpp src/workbench_model.cpp src/uv_view.cpp src/uv_canvas.cpp)
endif()
target_sources(UzAsset3D PRIVATE src/ops_uv.cpp)          # phase21 uv.charts operation family
target_sources(UzAsset3D PRIVATE src/ops_bake_maps.cpp)  # phase17 bake.maps operation family
target_sources(UzAsset3D PRIVATE src/ops_assets.cpp)   # references.readiness, assembly.measure/apply
target_sources(UzAsset3D PRIVATE src/ops_hair.cpp)        # phase24 hair operations: atlas, cards, LOD
target_link_libraries(UzAsset3D PRIVATE uzasset_core ${UZASSET_SYSTEM_LIBRARIES})
if(NOT WIN32) # src/ops_cli.cpp notes a refused allocation
    target_link_options(UzAsset3D PRIVATE LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=aligned_alloc)
endif()
if(WIN32)
    target_link_libraries(UzAsset3D PRIVATE bcrypt ws2_32 user32 gdi32 comctl32 comdlg32 shell32 ole32 uuid)
    target_link_options(UzAsset3D PRIVATE
        "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'")
endif()
target_sources(UzAsset3D PRIVATE src/ops_geometry_mesh.cpp)  # geometry_mesh family: simplify, layers, layer_search
target_sources(UzAsset3D PRIVATE src/ops_rig.cpp)            # phase25 rig operation family
target_sources(UzAsset3D PRIVATE src/ops_export.cpp src/gltf_skin_import.cpp)  # phase26 1.3-1.4 skinned GLB export
target_sources(UzAsset3D PRIVATE src/ops_production.cpp)     # phase27 production.inspect (read-only)
target_sources(UzAsset3D PRIVATE src/ops_delivery.cpp)       # phase26 1.1-1.2 delivery.consolidate
target_sources(UzAsset3D PRIVATE src/ops_skin.cpp)           # phase54 1.8 skin.trim
target_sources(UzAsset3D PRIVATE src/ops_material.cpp)       # material.merge
target_sources(UzAsset3D PRIVATE src/ops_eye.cpp)            # eye.fit
target_sources(UzAsset3D PRIVATE src/fbx_ops.cpp)            # phase31 export.fbx
target_sources(UzAsset3D PRIVATE src/blend_ops.cpp)          # phase31 export.blend
target_sources(UzAsset3D PRIVATE src/blend_import_ops.cpp)   # import.blend
target_sources(UzAsset3D PRIVATE src/ops_surface_probe.cpp)  # phase31 geometry.thickness, geometry.distance, uv.audit
target_sources(UzAsset3D PRIVATE src/ops_surface_edit.cpp)   # edits of a finished mesh: geometry.clay, geometry.compare, geometry.smooth, geometry.carry
target_sources(UzAsset3D PRIVATE src/ops_surface_work.cpp)   # work on surfaces: geometry.picture, geometry.lay_on, geometry.footing, geometry.cut, geometry.cut_with, geometry.tangents, geometry.subdivide, geometry.shell
target_sources(UzAsset3D PRIVATE src/ops_fit.cpp)            # equipment on every body: fit.ties, fit.shape
target_sources(UzAsset3D PRIVATE src/ops_contacts.cpp)       # posed parts: geometry.crossings, geometry.visible
target_include_directories(UzAsset3D SYSTEM PRIVATE third_party)
target_include_directories(UzAsset3D PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# phase28 release: reproducible PE (/Brepro replaces the link timestamp with a content hash) and static imports
# resolved from System32 only (/DEPENDENTLOADFLAG:0x800 = LOAD_LIBRARY_SEARCH_SYSTEM32), never beside the exe.
if(MSVC)
    target_compile_options(UzAsset3D PRIVATE /Brepro)
    target_link_options(UzAsset3D PRIVATE /Brepro /DEPENDENTLOADFLAG:0x800)
endif()

# Rig kernels that a script calls in its own process, many times per second. Not part of the release package.
add_library(uzasset_rig SHARED src/rig_library.cpp src/limb_contacts.cpp)
target_compile_features(uzasset_rig PRIVATE cxx_std_20)
target_include_directories(uzasset_rig PRIVATE include)
if(MSVC)
    target_compile_options(uzasset_rig PRIVATE /Brepro)
    target_link_options(uzasset_rig PRIVATE /Brepro)
else() # like the DLL, it offers its own functions only, not the C++ runtime linked into it
    set_target_properties(uzasset_rig PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(uzasset_rig PRIVATE LINKER:--exclude-libs,ALL)
endif()

# The workbench window on Linux: a program beside UzAsset3D, which needs no window system itself. It is made where SDL
# 3.2 or later and Fontconfig are installed: the packages libsdl3-dev and libfontconfig-dev of Debian and Ubuntu.
if(NOT WIN32)
    find_package(SDL3 3.2 QUIET CONFIG)
    find_package(Fontconfig QUIET)
    if(SDL3_FOUND AND Fontconfig_FOUND)
        set(imgui catalog/third_party/imgui)
        add_library(uzasset_imgui STATIC ${imgui}/imgui.cpp ${imgui}/imgui_draw.cpp ${imgui}/imgui_tables.cpp ${imgui}/imgui_widgets.cpp
            ${imgui}/imgui_impl_sdl3.cpp ${imgui}/imgui_impl_sdlrenderer3.cpp)
        target_compile_features(uzasset_imgui PUBLIC cxx_std_20)
        target_compile_options(uzasset_imgui PRIVATE ${UZASSET_NO_WARNINGS})
        target_include_directories(uzasset_imgui SYSTEM PUBLIC ${imgui})
        target_link_libraries(uzasset_imgui PUBLIC SDL3::SDL3)
        add_executable(UzAsset3DWorkbench src/workbench_linux.cpp src/workbench_model.cpp src/uv_canvas.cpp src/uv_paint.cpp
            $<FILTER:$<TARGET_OBJECTS:UzAsset3D>,EXCLUDE,/main\\.cpp\\.o$>)
        target_link_libraries(UzAsset3DWorkbench PRIVATE uzasset_core uzasset_imgui Fontconfig::Fontconfig ${UZASSET_SYSTEM_LIBRARIES})
        target_link_options(UzAsset3DWorkbench PRIVATE LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=aligned_alloc)
        target_include_directories(UzAsset3DWorkbench SYSTEM PRIVATE third_party)
        target_compile_options(UzAsset3DWorkbench PRIVATE ${UZASSET_WARNINGS})
        install(TARGETS UzAsset3DWorkbench RUNTIME DESTINATION .)
        install(FILES ${imgui}/LICENSE.txt DESTINATION . RENAME UzAsset3DWorkbench.imgui-license.txt)
    else()
        message(STATUS "SDL 3 or Fontconfig not found: no workbench window")
    endif()
endif()

foreach(target uzasset_core UzAsset3D uzasset_rig)
    target_compile_options(${target} PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(${target} PRIVATE ${UZASSET_DEFINITIONS})
endforeach()

include(CTest)
if(BUILD_TESTING)
    # The workbench without its window. It starts jobs with the UzAsset3D beside it.
    add_executable(workbench_model_tests tests/workbench_model_tests.cpp src/workbench_model.cpp src/uv_canvas.cpp
        "$<FILTER:$<TARGET_OBJECTS:UzAsset3D>,EXCLUDE,/(main|workbench|workbench_model|uv_view|uv_canvas)(\\.cpp)?\\.o(bj)?$>")
    add_dependencies(workbench_model_tests UzAsset3D)
    target_link_libraries(workbench_model_tests PRIVATE uzasset_core ${UZASSET_SYSTEM_LIBRARIES})
    if(WIN32)
        target_link_libraries(workbench_model_tests PRIVATE bcrypt ws2_32 user32 gdi32 comctl32 comdlg32 shell32 ole32 uuid)
    else()
        target_link_options(workbench_model_tests PRIVATE LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=aligned_alloc)
    endif()
    target_include_directories(workbench_model_tests SYSTEM PRIVATE third_party)
    target_compile_options(workbench_model_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(workbench_model_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_test(NAME workbench_model_tests COMMAND workbench_model_tests)
    set_tests_properties(workbench_model_tests PROPERTIES TIMEOUT 120)
    add_executable(uv_canvas_tests tests/uv_canvas_tests.cpp src/uv_canvas.cpp $<$<NOT:$<BOOL:${WIN32}>>:src/uv_paint.cpp>)
    target_link_libraries(uv_canvas_tests PRIVATE uzasset_core)
    target_compile_options(uv_canvas_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(uv_canvas_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_test(NAME uv_canvas_tests COMMAND uv_canvas_tests)
    set_tests_properties(uv_canvas_tests PROPERTIES TIMEOUT 30)
    if(TARGET UzAsset3DWorkbench) # The window opens, draws and closes when it is told to, where there is no screen.
        add_test(NAME workbench_window COMMAND timeout --preserve-status --kill-after=5 3 $<TARGET_FILE:UzAsset3DWorkbench>)
        set_tests_properties(workbench_window PROPERTIES TIMEOUT 30
            ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;SDL_RENDER_DRIVER=software;XDG_STATE_HOME=${CMAKE_CURRENT_BINARY_DIR}/workbench-state")
    endif()
    if(WIN32)
        add_executable(uv_view_tests tests/uv_view_tests.cpp src/uv_view.cpp src/uv_canvas.cpp)
        target_link_libraries(uv_view_tests PRIVATE uzasset_core user32 gdi32)
        target_compile_options(uv_view_tests PRIVATE ${UZASSET_WARNINGS})
        target_compile_definitions(uv_view_tests PRIVATE ${UZASSET_DEFINITIONS})
        add_test(NAME uv_view_tests COMMAND uv_view_tests)
        set_tests_properties(uv_view_tests PROPERTIES TIMEOUT 30)
    endif()
    add_executable(indexed_mesh_tests tests/indexed_mesh_tests.cpp)
    target_link_libraries(indexed_mesh_tests PRIVATE uzasset_core)
    target_compile_options(indexed_mesh_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME indexed_mesh_tests COMMAND indexed_mesh_tests)
    set_tests_properties(indexed_mesh_tests PROPERTIES TIMEOUT 30)
    add_executable(uv_islands_tests tests/uv_islands_tests.cpp)
    target_link_libraries(uv_islands_tests PRIVATE uzasset_core)
    target_compile_options(uv_islands_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME uv_islands_tests COMMAND uv_islands_tests)
    set_tests_properties(uv_islands_tests PROPERTIES TIMEOUT 30)
    add_executable(assembly_tests tests/assembly_tests.cpp)
    target_link_libraries(assembly_tests PRIVATE uzasset_core)
    target_compile_options(assembly_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME assembly_tests COMMAND assembly_tests)
    set_tests_properties(assembly_tests PROPERTIES TIMEOUT 30)
    add_executable(references_tests tests/references_tests.cpp)
    target_link_libraries(references_tests PRIVATE uzasset_core)
    target_include_directories(references_tests SYSTEM PRIVATE third_party)
    target_compile_options(references_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME references_tests COMMAND references_tests)
    set_tests_properties(references_tests PROPERTIES TIMEOUT 30)
    add_executable(production_inspect_tests tests/production_inspect_tests.cpp)
    target_link_libraries(production_inspect_tests PRIVATE uzasset_core)
    target_include_directories(production_inspect_tests SYSTEM PRIVATE third_party)
    target_compile_options(production_inspect_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME production_inspect_tests COMMAND production_inspect_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/production")
    set_tests_properties(production_inspect_tests PROPERTIES TIMEOUT 60)
    add_executable(production_writer_tests tests/production_writer_tests.cpp)
    target_link_libraries(production_writer_tests PRIVATE uzasset_core)
    target_include_directories(production_writer_tests SYSTEM PRIVATE third_party)
    target_compile_options(production_writer_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME production_writer_tests COMMAND production_writer_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/production")
    set_tests_properties(production_writer_tests PROPERTIES TIMEOUT 60)
    # The two suites below run the Python production runner of the Assets3D repository beside the native one. They exist
    # only when this checkout sits inside Assets3D (its submodule Toolbox); a standalone clone has no run.py to compare.
    find_program(UZ_PYTHON NAMES python python3)
    if(UZ_PYTHON AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../Pipeline/production/run.py")
        add_test(NAME production_writer_parity COMMAND "${UZ_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/production/writer_parity.py"
            --exe $<TARGET_FILE:production_writer_tests>)
        set_tests_properties(production_writer_parity PROPERTIES TIMEOUT 600)
        if(WIN32)
            string(SHA256 ownership_interop_build_key "${CMAKE_CURRENT_BINARY_DIR}")
            string(SUBSTRING "${ownership_interop_build_key}" 0 12 ownership_interop_build_key)
            add_test(NAME production_ownership_interop COMMAND "${UZ_PYTHON}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/production/ownership_interop.py"
                --exe $<TARGET_FILE:UzAsset3D>
                --work-root "${CMAKE_CURRENT_SOURCE_DIR}/../_tmp/toolbox-tests/ownership-${ownership_interop_build_key}")
            set_tests_properties(production_ownership_interop PROPERTIES TIMEOUT 120)
        endif()
    endif()
    add_executable(rig_tests tests/rig_tests.cpp)
    target_link_libraries(rig_tests PRIVATE uzasset_core)
    target_compile_options(rig_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME rig_tests COMMAND rig_tests)
    set_tests_properties(rig_tests PROPERTIES TIMEOUT 60)
    add_executable(limb_contacts_tests tests/limb_contacts_tests.cpp src/limb_contacts.cpp)
    target_compile_features(limb_contacts_tests PRIVATE cxx_std_20)
    target_include_directories(limb_contacts_tests PRIVATE include)
    target_compile_options(limb_contacts_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(limb_contacts_tests PRIVATE NOMINMAX)
    add_test(NAME limb_contacts_tests COMMAND limb_contacts_tests)
    set_tests_properties(limb_contacts_tests PROPERTIES TIMEOUT 30)
    add_executable(rom_tests tests/rom_tests.cpp)
    target_link_libraries(rom_tests PRIVATE uzasset_core)
    target_compile_options(rom_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME rom_tests COMMAND rom_tests)
    set_tests_properties(rom_tests PROPERTIES TIMEOUT 60)
    add_executable(hair_tests tests/hair_tests.cpp)
    target_link_libraries(hair_tests PRIVATE uzasset_core)
    target_compile_options(hair_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME hair_tests COMMAND hair_tests)
    set_tests_properties(hair_tests PROPERTIES TIMEOUT 30)
    add_executable(geometry_tests tests/geometry_tests.cpp)
    target_link_libraries(geometry_tests PRIVATE uzasset_core)
    target_compile_options(geometry_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME geometry_tests COMMAND geometry_tests)
    set_tests_properties(geometry_tests PROPERTIES TIMEOUT 60)
    add_executable(bending_tests tests/bending_tests.cpp)
    target_include_directories(bending_tests SYSTEM PRIVATE third_party)
    target_link_libraries(bending_tests PRIVATE uzasset_core)
    target_compile_options(bending_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME bending_tests COMMAND bending_tests)
    set_tests_properties(bending_tests PROPERTIES TIMEOUT 120)
    add_executable(contacts_tests tests/contacts_tests.cpp)
    target_link_libraries(contacts_tests PRIVATE uzasset_core)
    target_include_directories(contacts_tests SYSTEM PRIVATE third_party)
    target_compile_options(contacts_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME contacts_tests COMMAND contacts_tests)
    set_tests_properties(contacts_tests PROPERTIES TIMEOUT 60)
    add_executable(layers_tests tests/layers_tests.cpp)
    target_link_libraries(layers_tests PRIVATE uzasset_core)
    target_compile_options(layers_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME layers_tests COMMAND layers_tests)
    set_tests_properties(layers_tests PROPERTIES TIMEOUT 120)
    # phase20 1.1 representative decimation benchmark (no CTest entry; run tests/bench/run_geometry_bench.ps1)
    add_executable(geometry_bench tests/bench/geometry_bench.cpp src/gltf_import.cpp)
    target_link_libraries(geometry_bench PRIVATE uzasset_core uzasset_third_party $<$<PLATFORM_ID:Windows>:psapi>)
    target_include_directories(geometry_bench SYSTEM PRIVATE third_party third_party/meshoptimizer)
    target_compile_options(geometry_bench PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(geometry_bench PRIVATE ${UZASSET_DEFINITIONS})
    add_executable(bake_tests tests/bake_tests.cpp)
    target_link_libraries(bake_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(bake_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME bake_tests COMMAND bake_tests)
    set_tests_properties(bake_tests PROPERTIES TIMEOUT 120)
    # Real-pair parity with an approved Painter bake (phase22 1.4); skipped (77) unless UZ_BAKE_PARITY_LOW is set.
    add_executable(bake_parity_tests tests/bake_parity_tests.cpp src/gltf_import.cpp)
    target_link_libraries(bake_parity_tests PRIVATE uzasset_core uzasset_third_party)
    target_include_directories(bake_parity_tests SYSTEM PRIVATE third_party)
    target_compile_options(bake_parity_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(bake_parity_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_test(NAME bake_parity_tests COMMAND bake_parity_tests)
    set_tests_properties(bake_parity_tests PROPERTIES TIMEOUT 1200 SKIP_RETURN_CODE 77)
    add_executable(uv_charts_tests tests/uv_charts_tests.cpp)
    target_link_libraries(uv_charts_tests PRIVATE uzasset_core)
    target_compile_options(uv_charts_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME uv_charts_tests COMMAND uv_charts_tests)
    set_tests_properties(uv_charts_tests PROPERTIES TIMEOUT 120)
    add_executable(uv_audit_tests tests/uv_audit_tests.cpp)
    target_link_libraries(uv_audit_tests PRIVATE uzasset_core)
    target_compile_options(uv_audit_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME uv_audit_tests COMMAND uv_audit_tests)
    set_tests_properties(uv_audit_tests PROPERTIES TIMEOUT 30)
    add_executable(uv_checker_tests tests/uv_checker_tests.cpp)
    target_link_libraries(uv_checker_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(uv_checker_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME uv_checker_tests COMMAND uv_checker_tests)
    set_tests_properties(uv_checker_tests PROPERTIES TIMEOUT 60)
    # GLB writer tests: reload through the importer (gltf_import.cpp carries the cgltf implementation).
    add_executable(gltf_write_tests tests/gltf_write_tests.cpp src/gltf_import.cpp src/gltf_skin_import.cpp)
    target_link_libraries(gltf_write_tests PRIVATE uzasset_core uzasset_third_party)
    target_include_directories(gltf_write_tests SYSTEM PRIVATE third_party)
    target_compile_options(gltf_write_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(gltf_write_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_test(NAME gltf_write_tests COMMAND gltf_write_tests)
    set_tests_properties(gltf_write_tests PROPERTIES TIMEOUT 30)
    add_executable(public_headers_tests tests/public_headers_tests.cpp)
    target_link_libraries(public_headers_tests PRIVATE uzasset_core)
    target_include_directories(public_headers_tests SYSTEM PRIVATE third_party)
    target_compile_options(public_headers_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME public_headers_tests COMMAND public_headers_tests)
    set_tests_properties(public_headers_tests PROPERTIES TIMEOUT 30)
    add_executable(skin_trim_tests tests/skin_trim_tests.cpp)
    target_link_libraries(skin_trim_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(skin_trim_tests PRIVATE ${UZASSET_WARNINGS})
    target_include_directories(skin_trim_tests SYSTEM PRIVATE third_party)
    target_compile_definitions(skin_trim_tests PRIVATE NOMINMAX)
    add_test(NAME skin_trim_tests COMMAND skin_trim_tests)
    set_tests_properties(skin_trim_tests PROPERTIES TIMEOUT 60)
    add_executable(uv_pack_tests tests/uv_pack_tests.cpp)
    target_link_libraries(uv_pack_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(uv_pack_tests PRIVATE ${UZASSET_WARNINGS})
    target_include_directories(uv_pack_tests SYSTEM PRIVATE third_party)
    target_compile_definitions(uv_pack_tests PRIVATE NOMINMAX)
    add_test(NAME uv_pack_tests COMMAND uv_pack_tests)
    set_tests_properties(uv_pack_tests PROPERTIES TIMEOUT 120)
    add_executable(material_merge_tests tests/material_merge_tests.cpp)
    target_link_libraries(material_merge_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(material_merge_tests PRIVATE ${UZASSET_WARNINGS})
    target_include_directories(material_merge_tests SYSTEM PRIVATE third_party)
    target_compile_definitions(material_merge_tests PRIVATE NOMINMAX)
    add_test(NAME material_merge_tests COMMAND material_merge_tests)
    set_tests_properties(material_merge_tests PROPERTIES TIMEOUT 60)
    add_executable(eye_fit_tests tests/eye_fit_tests.cpp)
    target_link_libraries(eye_fit_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(eye_fit_tests PRIVATE ${UZASSET_WARNINGS})
    target_include_directories(eye_fit_tests SYSTEM PRIVATE third_party)
    target_compile_definitions(eye_fit_tests PRIVATE NOMINMAX)
    add_test(NAME eye_fit_tests COMMAND eye_fit_tests)
    set_tests_properties(eye_fit_tests PROPERTIES TIMEOUT 120)
    add_executable(fbx_tests tests/fbx_tests.cpp)
    target_link_libraries(fbx_tests PRIVATE uzasset_core uzasset_third_party)
    target_compile_options(fbx_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(fbx_tests PRIVATE NOMINMAX)
    add_test(NAME fbx_tests COMMAND fbx_tests)
    set_tests_properties(fbx_tests PROPERTIES TIMEOUT 60)
    add_executable(fit_tests tests/fit_tests.cpp)
    target_link_libraries(fit_tests PRIVATE uzasset_core)
    target_compile_options(fit_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(fit_tests PRIVATE NOMINMAX)
    add_test(NAME fit_tests COMMAND fit_tests)
    set_tests_properties(fit_tests PROPERTIES TIMEOUT 60)
    add_executable(blend_tests tests/blend_tests.cpp)
    target_link_libraries(blend_tests PRIVATE uzasset_core)
    target_compile_options(blend_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(blend_tests PRIVATE NOMINMAX)
    add_test(NAME blend_tests COMMAND blend_tests)
    set_tests_properties(blend_tests PROPERTIES TIMEOUT 60)
    add_executable(blend_read_tests tests/blend_read_tests.cpp)
    target_link_libraries(blend_read_tests PRIVATE uzasset_core)
    target_include_directories(blend_read_tests SYSTEM PRIVATE third_party)
    target_compile_options(blend_read_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(blend_read_tests PRIVATE NOMINMAX)
    add_test(NAME blend_read_tests COMMAND blend_read_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/blend-read")
    set_tests_properties(blend_read_tests PROPERTIES TIMEOUT 60)
    # Lays two FBX side by side (phase31); a tool for the comparison with Blender's files, no CTest entry.
    add_executable(fbx_compare tests/fbx_compare.cpp)
    target_link_libraries(fbx_compare PRIVATE uzasset_core)
    target_include_directories(fbx_compare SYSTEM PRIVATE third_party)
    target_compile_options(fbx_compare PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(fbx_compare PRIVATE NOMINMAX)
    add_executable(delivery_tests tests/delivery_tests.cpp src/gltf_import.cpp src/gltf_skin_import.cpp)
    target_link_libraries(delivery_tests PRIVATE uzasset_core uzasset_third_party)
    target_include_directories(delivery_tests SYSTEM PRIVATE third_party)
    target_compile_options(delivery_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(delivery_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_test(NAME delivery_tests COMMAND delivery_tests)
    set_tests_properties(delivery_tests PROPERTIES TIMEOUT 60)
    if(NOT WIN32)
        add_executable(posix_tests tests/posix_tests.cpp)
        target_link_libraries(posix_tests PRIVATE uzasset_core)
        target_compile_options(posix_tests PRIVATE ${UZASSET_WARNINGS})
        add_test(NAME posix_tests COMMAND posix_tests)
        set_tests_properties(posix_tests PROPERTIES TIMEOUT 60)
    endif()

    add_executable(uv_tests tests/uv_tests.cpp)
    target_link_libraries(uv_tests PRIVATE uzasset_core)
    target_compile_options(uv_tests PRIVATE ${UZASSET_WARNINGS})
    add_test(NAME uv_tests COMMAND uv_tests)
    set_tests_properties(uv_tests PROPERTIES TIMEOUT 120)
endif()

if(BUILD_TESTING)
    add_executable(ops_assets_fixture tests/ops_assets_fixture.cpp)
    target_link_libraries(ops_assets_fixture PRIVATE uzasset_core)
    target_compile_options(ops_assets_fixture PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(ops_assets_fixture PRIVATE ${UZASSET_DEFINITIONS})
    add_executable(uzpainter_mock_server tests/uzpainter_mock_server.cpp)
    target_link_libraries(uzpainter_mock_server PRIVATE uzasset_core uzasset_third_party ${UZASSET_SYSTEM_LIBRARIES})
    target_include_directories(uzpainter_mock_server SYSTEM PRIVATE third_party)
    target_compile_options(uzpainter_mock_server PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(uzpainter_mock_server PRIVATE ${UZASSET_DEFINITIONS})
    add_executable(uzpainter_client_tests tests/uzpainter_client_tests.cpp)
    target_link_libraries(uzpainter_client_tests PRIVATE uzasset_core uzasset_third_party)
    target_include_directories(uzpainter_client_tests SYSTEM PRIVATE third_party)
    target_compile_options(uzpainter_client_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(uzpainter_client_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_dependencies(uzpainter_client_tests uzpainter_mock_server)
    add_test(NAME uzpainter_client_tests COMMAND uzpainter_client_tests $<TARGET_FILE:uzpainter_mock_server>)
    set_tests_properties(uzpainter_client_tests PROPERTIES TIMEOUT 120)
    add_executable(generation_mock_server tests/generation_mock_server.cpp)
    target_link_libraries(generation_mock_server PRIVATE uzasset_core uzasset_third_party ${UZASSET_SYSTEM_LIBRARIES})
    target_include_directories(generation_mock_server SYSTEM PRIVATE third_party)
    target_compile_options(generation_mock_server PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(generation_mock_server PRIVATE ${UZASSET_DEFINITIONS})
    add_executable(generation_client_tests tests/generation_client_tests.cpp)
    target_link_libraries(generation_client_tests PRIVATE uzasset_core uzasset_third_party ${UZASSET_SYSTEM_LIBRARIES})
    target_include_directories(generation_client_tests SYSTEM PRIVATE third_party)
    target_compile_options(generation_client_tests PRIVATE ${UZASSET_WARNINGS})
    target_compile_definitions(generation_client_tests PRIVATE ${UZASSET_DEFINITIONS})
    add_dependencies(generation_client_tests generation_mock_server)
    add_test(NAME generation_client_tests COMMAND generation_client_tests $<TARGET_FILE:generation_mock_server>)
    set_tests_properties(generation_client_tests PROPERTIES TIMEOUT 120)
endif()

# Scripts that drive the executable, its service and its windows, in PowerShell 7. Linux seldom has it, so there they
# are left out without it, and everything else is still tested.
if(BUILD_TESTING)
    if(WIN32)
        find_program(POWERSHELL_EXECUTABLE pwsh REQUIRED)
    else()
        find_program(POWERSHELL_EXECUTABLE pwsh)
        if(NOT POWERSHELL_EXECUTABLE)
            message(STATUS "PowerShell 7 (pwsh) not found: no integration tests")
        endif()
    endif()
endif()

if(BUILD_TESTING AND POWERSHELL_EXECUTABLE)
    add_test(NAME cli_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(cli_integration PROPERTIES TIMEOUT 120)
    add_test(NAME service_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/service_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(service_integration PROPERTIES TIMEOUT 180)
    add_test(NAME jobs_contract_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/jobs_contract_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(jobs_contract_integration PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
    add_test(NAME mcp_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(mcp_integration PROPERTIES TIMEOUT 180)
    add_test(NAME operations_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/operations_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(operations_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_uv_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_uv_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_uv_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_bake_maps_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_bake_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_bake_maps_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_geometry_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_geometry_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_geometry_integration PROPERTIES TIMEOUT 300)
    # Asset operation family (src/ops_assets.cpp): fixture writer for assembly documents, then CLI and job checks.
    add_test(NAME ops_assets_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_assets_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>
        -Fixture $<TARGET_FILE:ops_assets_fixture> -ReferencesFixture $<TARGET_FILE:references_tests>)
    set_tests_properties(ops_assets_integration PROPERTIES TIMEOUT 180)
    add_test(NAME ops_production_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_production_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>
        -Fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/production")
    set_tests_properties(ops_production_integration PROPERTIES TIMEOUT 120)
    add_test(NAME ops_hair_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_hair_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_hair_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_rig_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_rig_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_rig_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_export_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_export_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_export_integration PROPERTIES TIMEOUT 300)
    add_test(NAME ops_skin_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_skin_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:skin_trim_tests>)
    set_tests_properties(ops_skin_integration PROPERTIES TIMEOUT 120)
    add_test(NAME ops_material_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_material_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:material_merge_tests>)
    set_tests_properties(ops_material_integration PROPERTIES TIMEOUT 120)
    add_test(NAME ops_eye_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_eye_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:eye_fit_tests>)
    set_tests_properties(ops_eye_integration PROPERTIES TIMEOUT 120)
    add_test(NAME fbx_ops_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/fbx_ops_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:fbx_tests>)
    set_tests_properties(fbx_ops_integration PROPERTIES TIMEOUT 120)
    add_test(NAME blend_ops_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/blend_ops_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:blend_tests>)
    set_tests_properties(blend_ops_integration PROPERTIES TIMEOUT 120)
    add_test(NAME blend_import_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/blend_import_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:blend_tests>)
    set_tests_properties(blend_import_integration PROPERTIES TIMEOUT 120)
    add_test(NAME surface_probe_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/surface_probe_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:geometry_tests>)
    set_tests_properties(surface_probe_integration PROPERTIES TIMEOUT 60)
    add_test(NAME contacts_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/contacts_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:contacts_tests>)
    set_tests_properties(contacts_integration PROPERTIES TIMEOUT 60)
    add_test(NAME surface_edit_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/surface_edit_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:geometry_tests>)
    set_tests_properties(surface_edit_integration PROPERTIES TIMEOUT 60)
    add_test(NAME surface_work_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/surface_work_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:geometry_tests>)
    set_tests_properties(surface_work_integration PROPERTIES TIMEOUT 120)
    add_test(NAME fit_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/fit_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D> -Fixture $<TARGET_FILE:fit_tests>)
    set_tests_properties(fit_integration PROPERTIES TIMEOUT 120)
    add_test(NAME ops_delivery_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/ops_delivery_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(ops_delivery_integration PROPERTIES TIMEOUT 300)
    add_test(NAME cook_preview_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/cook_preview_tests.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(cook_preview_integration PROPERTIES TIMEOUT 120)
    # phase28 release qualification: installs the package to a fresh prefix and checks its contents, PE imports,
    # notices, SBOM and an offline smoke of one operation per namespace from a non-ASCII path.
    add_test(NAME release_qualification COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/release_qualification.ps1" -CMake "${CMAKE_COMMAND}"
        -Build "${CMAKE_CURRENT_BINARY_DIR}" -Config $<CONFIG> -ReferencesFixture $<TARGET_FILE:references_tests>
        -AssetsFixture $<TARGET_FILE:ops_assets_fixture> -FitFixture $<TARGET_FILE:fit_tests>)
    set_tests_properties(release_qualification PROPERTIES TIMEOUT 600 LABELS "release" RUN_SERIAL TRUE)
    # phase28 1.3 security corpus: malformed GLB/glTF, malicious paths, API authentication, planted DLLs.
    add_test(NAME security_corpus COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/security_corpus.ps1" -Exe $<TARGET_FILE:UzAsset3D>)
    set_tests_properties(security_corpus PROPERTIES TIMEOUT 300 LABELS "release" RUN_SERIAL TRUE)
    # phase28 1.4 job-service matrix: throughput, memory, cancellation, deadline, memory limit, crash recovery.
    add_test(NAME job_matrix COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/job_matrix.ps1" -Exe $<TARGET_FILE:UzAsset3D> -ThroughputJobs 4)
    set_tests_properties(job_matrix PROPERTIES TIMEOUT 900 LABELS "release" RUN_SERIAL TRUE)
    option(UZASSET_REPRODUCIBILITY_TEST "Build the release package twice and compare it byte for byte (slow)" OFF)
    if(UZASSET_REPRODUCIBILITY_TEST)
        add_test(NAME release_reproducibility COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/release_reproducibility.ps1" -CMake "${CMAKE_COMMAND}"
            -Generator "${CMAKE_GENERATOR}" -Config $<CONFIG>)
        set_tests_properties(release_reproducibility PROPERTIES TIMEOUT 3600 LABELS "release-slow" RUN_SERIAL TRUE)
    endif()
endif()

if(BUILD_TESTING AND WIN32) # scripts that drive the windows of the .exe and the renderer DLL
    option(UZASSET_WORKBENCH_TESTS "Run native desktop workbench integration tests" OFF)
    set(UZASSET_PREVIEW_RUNTIME "" CACHE FILEPATH "Optional trusted UzEngine DLL for GPU preview tests")
    if(UZASSET_WORKBENCH_TESTS OR UZASSET_PREVIEW_RUNTIME)
        add_test(NAME workbench_fixture COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/cook_preview_tests.ps1" -FixtureOnly
            -FixtureDirectory "${CMAKE_CURRENT_BINARY_DIR}/preview-fixture")
        set_tests_properties(workbench_fixture PROPERTIES TIMEOUT 30 FIXTURES_SETUP workbench_source)
    endif()
    if(UZASSET_WORKBENCH_TESTS)
        set(workbench_gpu_args)
        if(UZASSET_PREVIEW_RUNTIME)
            list(APPEND workbench_gpu_args -Renderer "${UZASSET_PREVIEW_RUNTIME}" -GpuCapture)
        endif()
        add_test(NAME workbench_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/workbench_integration.ps1"
            -Exe $<TARGET_FILE:UzAsset3D>
            -Source "${CMAKE_CURRENT_BINARY_DIR}/preview-fixture/asymmetric-tetrahedron.glb"
            -WorkRoot "${CMAKE_CURRENT_BINARY_DIR}/test-work" ${workbench_gpu_args})
        set_tests_properties(workbench_integration PROPERTIES TIMEOUT 180 LABELS "desktop"
            RUN_SERIAL TRUE FIXTURES_REQUIRED workbench_source)
        add_test(NAME workbench_preview_failure COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/workbench_preview_failure.ps1"
            -Exe $<TARGET_FILE:UzAsset3D>
            -Source "${CMAKE_CURRENT_BINARY_DIR}/preview-fixture/asymmetric-tetrahedron.glb"
            -WorkRoot "${CMAKE_CURRENT_BINARY_DIR}/test-work")
        set_tests_properties(workbench_preview_failure PROPERTIES TIMEOUT 60 LABELS "desktop"
            RUN_SERIAL TRUE FIXTURES_REQUIRED workbench_source)
    endif()
    if(UZASSET_PREVIEW_RUNTIME)
        add_test(NAME preview_integration COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/preview_integration.ps1"
            -Exe $<TARGET_FILE:UzAsset3D> -Renderer "${UZASSET_PREVIEW_RUNTIME}"
            -CookFixture "${CMAKE_CURRENT_BINARY_DIR}/preview-fixture/asymmetric-tetrahedron.glb"
            -WorkRoot "${CMAKE_CURRENT_BINARY_DIR}/test-work")
        set_tests_properties(preview_integration PROPERTIES TIMEOUT 180 LABELS "gpu" RUN_SERIAL TRUE
            FIXTURES_REQUIRED workbench_source)
    endif()
endif()

install(TARGETS UzAsset3D RUNTIME DESTINATION .)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/UzAsset3D.sbom.json" DESTINATION .)
# phase28 1.1: SHA-256 manifest of the package files (sha256sum format), written after them at install time.
install(CODE [[
    set(sums "")
    foreach(name IN ITEMS $<TARGET_FILE_NAME:UzAsset3D> UzAsset3D.sbom.json
            $<$<TARGET_EXISTS:UzAsset3DWorkbench>:UzAsset3DWorkbench UzAsset3DWorkbench.imgui-license.txt>)
        file(SHA256 "${CMAKE_INSTALL_PREFIX}/${name}" sum)
        string(APPEND sums "${sum}  ${name}\n")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_INSTALL_PREFIX}/UzAsset3D.sha256" NEWLINE_STYLE UNIX CONTENT "${sums}")
]])
