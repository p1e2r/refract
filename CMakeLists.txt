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
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)

# ---- Refract ----
file(GLOB_RECURSE REFRACT_SRC CONFIGURE_DEPENDS src/*.cpp)
add_executable(refract ${REFRACT_SRC})
target_include_directories(refract PRIVATE src)
target_link_libraries(refract PRIVATE SDL3::SDL3-static imgui miniz)
if(APPLE)
  target_link_libraries(refract PRIVATE "-framework OpenGL")
  set_target_properties(refract PROPERTIES MACOSX_BUNDLE OFF)
elseif(WIN32)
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
  add_executable(test_formats_vfs tests/test_formats_vfs.cpp src/core/vfs.cpp src/formats/keyvalues.cpp)
  target_include_directories(test_formats_vfs PRIVATE src)
  target_link_libraries(test_formats_vfs PRIVATE miniz)
  add_executable(test_vtf tests/test_vtf.cpp src/formats/vtf.cpp)
  target_include_directories(test_vtf PRIVATE src)
  add_test(NAME formats_vfs COMMAND test_formats_vfs)
  add_test(NAME vtf COMMAND test_vtf)
endif()
