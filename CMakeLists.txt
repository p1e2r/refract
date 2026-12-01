cmake_minimum_required(VERSION 3.24)
project(Refract VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ---- SDL3 ----
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
  GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
  GIT_TAG release-3.4.8
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(SDL3)

# ---- miniz (zip64 reader) ----
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miniz
  GIT_REPOSITORY https://github.com/richgel999/miniz.git
  GIT_TAG 3.1.0
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(miniz)

# ---- Vulkan: headers, volk (runtime loader, no link-time dependency), VMA, glslang (build-time shader compiler) ----
set(RF_VK_SDK_TAG vulkan-sdk-1.4.350.1)
FetchContent_Declare(VulkanHeaders
  GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
  GIT_TAG ${RF_VK_SDK_TAG}
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(VulkanHeaders)
# volk and VMA are compiled/used directly (their own CMake would look for an installed SDK)
FetchContent_Declare(volk
  GIT_REPOSITORY https://github.com/zeux/volk.git
  GIT_TAG ${RF_VK_SDK_TAG}
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR none)
FetchContent_Declare(VulkanMemoryAllocator
  GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
  GIT_TAG v3.4.0
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(volk VulkanMemoryAllocator)
add_library(volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(volk PUBLIC ${volk_SOURCE_DIR})
target_compile_definitions(volk PUBLIC VK_NO_PROTOTYPES)
target_link_libraries(volk PUBLIC Vulkan::Headers ${CMAKE_DL_LIBS})
add_library(vma INTERFACE)
target_include_directories(vma SYSTEM INTERFACE ${vulkanmemoryallocator_SOURCE_DIR}/include)

set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_JS OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glslang
  GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
  GIT_TAG ${RF_VK_SDK_TAG}
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(glslang)

# ---- Dear ImGui (no CMake of its own) ----
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.93.1
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static volk)

# ---- Jolt Physics (MIT) ----
# Portable defaults: no AVX2/AVX512 etc. so release binaries run on any x86-64 with SSE4.2; ignored on arm64.
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(USE_AVX OFF CACHE BOOL "" FORCE)
set(USE_AVX2 OFF CACHE BOOL "" FORCE)
set(USE_AVX512 OFF CACHE BOOL "" FORCE)
set(USE_LZCNT OFF CACHE BOOL "" FORCE)
set(USE_TZCNT OFF CACHE BOOL "" FORCE)
set(USE_F16C OFF CACHE BOOL "" FORCE)
set(USE_FMADD OFF CACHE BOOL "" FORCE)
FetchContent_Declare(JoltPhysics
  GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
  GIT_TAG v5.4.0
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR Build)
FetchContent_MakeAvailable(JoltPhysics)

# ---- Squirrel 3.2 (MIT) for VScript: core + sqstdlib (blob, math, string, aux; no io/system) ----
FetchContent_Declare(squirrel
  GIT_REPOSITORY https://github.com/albertodemichelis/squirrel.git
  GIT_TAG v3.2
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(squirrel)
file(GLOB RF_SQ_CORE ${squirrel_SOURCE_DIR}/squirrel/*.cpp)
add_library(rf_squirrel STATIC ${RF_SQ_CORE}
  ${squirrel_SOURCE_DIR}/sqstdlib/sqstdaux.cpp ${squirrel_SOURCE_DIR}/sqstdlib/sqstdblob.cpp
  ${squirrel_SOURCE_DIR}/sqstdlib/sqstdstream.cpp ${squirrel_SOURCE_DIR}/sqstdlib/sqstdmath.cpp
  ${squirrel_SOURCE_DIR}/sqstdlib/sqstdstring.cpp ${squirrel_SOURCE_DIR}/sqstdlib/sqstdrex.cpp)
target_include_directories(rf_squirrel SYSTEM PUBLIC ${squirrel_SOURCE_DIR}/include)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(rf_squirrel PUBLIC _SQ64)
endif()
if(MSVC)
  target_compile_options(rf_squirrel PRIVATE /w)
  target_compile_definitions(rf_squirrel PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(rf_squirrel PRIVATE -w -fno-strict-aliasing)
endif()

# ---- dr_libs (dr_mp3 for MP3 decoding; public domain / MIT-0, header-only) ----
FetchContent_Declare(dr_libs
  GIT_REPOSITORY https://github.com/mackron/dr_libs.git
  GIT_TAG dfbebc36e7a17a0f9511798c1bd77d96f0e74413
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(dr_libs)
add_library(rf_dr_libs INTERFACE)
target_include_directories(rf_dr_libs SYSTEM INTERFACE ${dr_libs_SOURCE_DIR})

# ---- ENet (MIT, lsalzman/enet): reliable/unreliable UDP transport for co-op (src/net) ----
FetchContent_Declare(enet
  GIT_REPOSITORY https://github.com/lsalzman/enet.git
  GIT_TAG v1.3.18
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(enet)
add_library(rf_enet STATIC
  ${enet_SOURCE_DIR}/callbacks.c ${enet_SOURCE_DIR}/compress.c ${enet_SOURCE_DIR}/host.c ${enet_SOURCE_DIR}/list.c
  ${enet_SOURCE_DIR}/packet.c ${enet_SOURCE_DIR}/peer.c ${enet_SOURCE_DIR}/protocol.c
  ${enet_SOURCE_DIR}/unix.c ${enet_SOURCE_DIR}/win32.c)
target_include_directories(rf_enet SYSTEM PUBLIC ${enet_SOURCE_DIR}/include)
if(WIN32)
  target_link_libraries(rf_enet PUBLIC ws2_32 winmm)
  target_compile_definitions(rf_enet PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_definitions(rf_enet PRIVATE HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1 HAS_SOCKLEN_T=1)
endif()
if(MSVC)
  target_compile_options(rf_enet PRIVATE /w)
else()
  target_compile_options(rf_enet PRIVATE -w)
endif()

# ---- Refract ----
file(GLOB_RECURSE REFRACT_SRC CONFIGURE_DEPENDS src/*.cpp)
# Shaders: GLSL 450 sources compiled to SPIR-V at build time and embedded (plus GLSL text for the GL fallback)
file(GLOB RF_SHADERS CONFIGURE_DEPENDS src/render/shaders/*.glsl src/render/shaders/*.vert src/render/shaders/*.frag)
set(RF_SHADER_GEN ${CMAKE_CURRENT_BINARY_DIR}/generated/shaders_gen.cpp)
add_custom_command(OUTPUT ${RF_SHADER_GEN}
  COMMAND ${CMAKE_COMMAND} -DGLSLANG=$<TARGET_FILE:glslang-standalone>
          -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders
          -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/generated/shaders
          -DOUT=${RF_SHADER_GEN} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShaders.cmake
  DEPENDS ${RF_SHADERS} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShaders.cmake glslang-standalone
  COMMENT "Compiling shaders to SPIR-V"
  VERBATIM)
add_executable(refract ${REFRACT_SRC} ${RF_SHADER_GEN})
target_include_directories(refract PRIVATE src)
target_link_libraries(refract PRIVATE volk vma)
# Jolt's PUBLIC compile definitions (JPH_*) propagate to refract through this link.
target_link_libraries(refract PRIVATE SDL3::SDL3-static imgui miniz Jolt rf_squirrel)
target_link_libraries(refract PRIVATE rf_dr_libs rf_enet)
if(APPLE)
  target_link_libraries(refract PRIVATE "-framework OpenGL")
  # Refract.app: high-DPI bundle; Vulkan via MoltenVK bundled in Contents/Frameworks (loaded at runtime, see
  # rhi::prepareVulkanLoader). Without MoltenVK the app still runs on the OpenGL 4.1 fallback.
  option(REFRACT_MACOS_BUNDLE "Build Refract.app" ON)
  set(REFRACT_MOLTENVK "" CACHE FILEPATH "libMoltenVK.dylib to bundle (e.g. from the KhronosGroup/MoltenVK release, universal)")
  set(REFRACT_VULKAN_LOADER "" CACHE FILEPATH "Optional libvulkan.1.dylib to bundle (Vulkan loader; enables validation layers)")
  if(NOT REFRACT_MOLTENVK)
    find_library(RF_MOLTENVK_LIB NAMES MoltenVK PATHS /opt/homebrew/lib /usr/local/lib NO_DEFAULT_PATH)
    if(RF_MOLTENVK_LIB)
      set(REFRACT_MOLTENVK ${RF_MOLTENVK_LIB})
    endif()
  endif()
  if(REFRACT_MACOS_BUNDLE)
    target_sources(refract PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/packaging/refract.icns)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/packaging/refract.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(refract PROPERTIES
      MACOSX_BUNDLE_ICON_FILE refract.icns
      MACOSX_BUNDLE ON
      OUTPUT_NAME Refract
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in
      MACOSX_BUNDLE_BUNDLE_NAME Refract
      MACOSX_BUNDLE_GUI_IDENTIFIER com.p1e2r.refract
      MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
      MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    set(RF_APP_CONTENTS $<TARGET_BUNDLE_CONTENT_DIR:refract>)
    set(RF_ICD_PATH "../../../Frameworks/libMoltenVK.dylib")   # relative to Contents/Resources/vulkan/icd.d
  else()
    set(RF_APP_CONTENTS $<TARGET_FILE_DIR:refract>)
    set(RF_ICD_PATH "./libMoltenVK.dylib")
  endif()
  if(REFRACT_MOLTENVK)
    message(STATUS "Bundling MoltenVK: ${REFRACT_MOLTENVK}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/MoltenVK_icd.json
      "{\n  \"file_format_version\": \"1.0.0\",\n  \"ICD\": {\n    \"library_path\": \"${RF_ICD_PATH}\",\n    \"api_version\": \"1.2.0\",\n    \"is_portability_driver\": true\n  }\n}\n")
    if(REFRACT_MACOS_BUNDLE)
      set(RF_FW ${RF_APP_CONTENTS}/Frameworks)
      set(RF_ICD_DIR ${RF_APP_CONTENTS}/Resources/vulkan/icd.d)
    else()
      set(RF_FW ${RF_APP_CONTENTS})
      set(RF_ICD_DIR ${RF_APP_CONTENTS})
    endif()
    add_custom_command(TARGET refract POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory ${RF_FW} ${RF_ICD_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy ${REFRACT_MOLTENVK} ${RF_FW}/libMoltenVK.dylib
      COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/MoltenVK_icd.json ${RF_ICD_DIR}/MoltenVK_icd.json
      VERBATIM)
    if(REFRACT_VULKAN_LOADER)
      add_custom_command(TARGET refract POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${REFRACT_VULKAN_LOADER} ${RF_FW}/libvulkan.1.dylib
        VERBATIM)
    endif()
  else()
    message(STATUS "MoltenVK not found: Refract.app will use a system Vulkan loader if present, else OpenGL")
  endif()
elseif(WIN32)
  target_sources(refract PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/packaging/refract.rc)
  target_link_libraries(refract PRIVATE opengl32)
  set_target_properties(refract PROPERTIES WIN32_EXECUTABLE ON)
else()
  find_package(OpenGL REQUIRED)
  target_link_libraries(refract PRIVATE OpenGL::GL)
endif()
if(MSVC)
  target_compile_options(refract PRIVATE /W3 /utf-8)
  target_compile_definitions(refract PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
  target_compile_options(refract PRIVATE -Wall -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

# ---- optional unit tests (format parsers) ----
option(REFRACT_TESTS "Build format unit tests" OFF)
if(REFRACT_TESTS)
  enable_testing()
  add_executable(test_formats_vfs tests/test_formats_vfs.cpp src/core/vfs.cpp src/core/lzma.cpp src/formats/keyvalues.cpp)
  target_include_directories(test_formats_vfs PRIVATE src)
  target_link_libraries(test_formats_vfs PRIVATE miniz)
  add_executable(test_vtf tests/test_vtf.cpp src/formats/vtf.cpp)
  target_include_directories(test_vtf PRIVATE src)
  add_test(NAME formats_vfs COMMAND test_formats_vfs)
  add_test(NAME vtf COMMAND test_vtf)
  # co-op networking: wire codecs, delta snapshots under loss, map hash, ENet loopback + latency/loss simulator (no game needed)
  add_executable(test_net tests/test_net.cpp src/net/protocol.cpp src/net/transport.cpp)
  target_include_directories(test_net PRIVATE src)
  target_link_libraries(test_net PRIVATE rf_enet)
  add_test(NAME net COMMAND test_net)
  # two-process co-op scenarios (host + client, network simulator, portals, carried cube, map mismatch); needs python3 + xvfb-run
  find_package(Python3 COMPONENTS Interpreter QUIET)
  find_program(RF_XVFB xvfb-run)
  if(Python3_FOUND AND RF_XVFB AND NOT WIN32)
    add_test(NAME net_scenarios COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/net/run_net_tests.py $<TARGET_FILE:refract>)
    set_tests_properties(net_scenarios PROPERTIES TIMEOUT 900)
  endif()
  # model reader + skeletal animation (original procedural models from tools/make_test_model.py; run from the repo root)
  add_executable(test_mdl tests/test_mdl.cpp src/formats/mdl.cpp src/formats/mdl_anim.cpp src/core/vfs.cpp src/core/lzma.cpp)
  target_include_directories(test_mdl PRIVATE src)
  target_link_libraries(test_mdl PRIVATE miniz)
  add_test(NAME mdl COMMAND test_mdl WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  add_executable(test_mdl_anim tests/test_mdl_anim.cpp src/formats/mdl.cpp src/formats/mdl_anim.cpp src/core/vfs.cpp src/core/lzma.cpp)
  target_include_directories(test_mdl_anim PRIVATE src)
  target_link_libraries(test_mdl_anim PRIVATE miniz)
  add_test(NAME mdl_anim COMMAND test_mdl_anim WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  # VScript: Squirrel VM + API on a bare EntitySystem, original test scripts in tests/vscripts/
  add_executable(test_vscript tests/test_vscript.cpp src/script/vscript.cpp src/game/entities.cpp src/formats/bsp.cpp
    src/core/vfs.cpp src/core/lzma.cpp)
  target_include_directories(test_vscript PRIVATE src)
  target_link_libraries(test_vscript PRIVATE miniz rf_squirrel)
  target_compile_definitions(test_vscript PRIVATE RF_TEST_VSCRIPTS="${CMAKE_CURRENT_SOURCE_DIR}/tests/vscripts")
  add_test(NAME vscript COMMAND test_vscript)
  # audio: decoders, soundscripts/soundscapes, offline mixer (no audio device needed)
  add_executable(test_audio tests/test_audio.cpp src/audio/decode.cpp src/audio/mixer.cpp src/audio/soundscripts.cpp
    src/audio/audio.cpp src/audio/default_sounds.cpp src/core/vfs.cpp src/core/lzma.cpp src/formats/keyvalues.cpp)
  target_include_directories(test_audio PRIVATE src)
  target_link_libraries(test_audio PRIVATE miniz rf_dr_libs SDL3::SDL3-static)
  add_test(NAME audio COMMAND test_audio)
  set_tests_properties(audio PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
  # scenes + closed captions: synthetic scenes.image / closecaption data from tools/make_test_scenes.py
  add_executable(test_scenes tests/test_scenes.cpp src/scenes/vcd.cpp src/scenes/scenes_image.cpp src/scenes/captions.cpp
    src/scenes/scene_player.cpp src/game/entities.cpp src/formats/bsp.cpp src/core/vfs.cpp src/core/lzma.cpp src/formats/keyvalues.cpp)
  target_include_directories(test_scenes PRIVATE src)
  target_link_libraries(test_scenes PRIVATE miniz)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME scenes_data COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/make_test_scenes.py ${CMAKE_CURRENT_BINARY_DIR}/test_scenes_v2)
    add_test(NAME scenes_data_v3 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/make_test_scenes.py ${CMAKE_CURRENT_BINARY_DIR}/test_scenes_v3 --version 3)
    add_test(NAME scenes COMMAND test_scenes ${CMAKE_CURRENT_BINARY_DIR}/test_scenes_v2 ${CMAKE_CURRENT_BINARY_DIR}/test_scenes_v3)
    set_tests_properties(scenes_data scenes_data_v3 PROPERTIES FIXTURES_SETUP scenes_data)
    set_tests_properties(scenes PROPERTIES FIXTURES_REQUIRED scenes_data)
  endif()
  # DMX (.pcf) reader + VTF sprite sheets: round trips and truncation/mutation fuzz, under ASan/UBSan where available;
  # also parses the procedural pack from tools/make_test_particles.py
  add_executable(test_dmx tests/test_dmx.cpp src/formats/dmx.cpp src/formats/vtf_sheet.cpp)
  target_include_directories(test_dmx PRIVATE src)
  option(REFRACT_TEST_SANITIZE "Build test_dmx with AddressSanitizer + UndefinedBehaviorSanitizer" ON)
  if(REFRACT_TEST_SANITIZE AND NOT MSVC)
    target_compile_options(test_dmx PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(test_dmx PRIVATE -fsanitize=address,undefined)
  endif()
  if(Python3_FOUND)
    add_test(NAME particles_data COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/make_test_particles.py ${CMAKE_CURRENT_BINARY_DIR}/test_particles)
    set_tests_properties(particles_data PROPERTIES FIXTURES_SETUP particles_data)
    add_test(NAME dmx COMMAND test_dmx ${CMAKE_CURRENT_BINARY_DIR}/test_particles)
    set_tests_properties(dmx PROPERTIES FIXTURES_REQUIRED particles_data)
  else()
    add_test(NAME dmx COMMAND test_dmx)
  endif()
endif()
