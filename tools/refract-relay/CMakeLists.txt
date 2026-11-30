# Standalone build of the Refract co-op relay (does not need the game's dependencies, only ENet):
#   cmake -S tools/refract-relay -B build-relay -DCMAKE_BUILD_TYPE=Release && cmake --build build-relay
cmake_minimum_required(VERSION 3.20)
project(refract_relay C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)
FetchContent_Declare(enet
  GIT_REPOSITORY https://github.com/lsalzman/enet.git
  GIT_TAG v1.3.18
  GIT_SHALLOW ON
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(enet)
add_library(relay_enet STATIC
  ${enet_SOURCE_DIR}/callbacks.c ${enet_SOURCE_DIR}/compress.c ${enet_SOURCE_DIR}/host.c ${enet_SOURCE_DIR}/list.c
  ${enet_SOURCE_DIR}/packet.c ${enet_SOURCE_DIR}/peer.c ${enet_SOURCE_DIR}/protocol.c
  ${enet_SOURCE_DIR}/unix.c ${enet_SOURCE_DIR}/win32.c)
target_include_directories(relay_enet SYSTEM PUBLIC ${enet_SOURCE_DIR}/include)
if(WIN32)
  target_link_libraries(relay_enet PUBLIC ws2_32 winmm)
  target_compile_definitions(relay_enet PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_definitions(relay_enet PRIVATE HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1 HAS_SOCKLEN_T=1)
  target_compile_options(relay_enet PRIVATE -w)
endif()
add_executable(refract-relay relay.cpp)
target_link_libraries(refract-relay PRIVATE relay_enet)
install(TARGETS refract-relay RUNTIME DESTINATION bin)
