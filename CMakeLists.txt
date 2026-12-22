cmake_minimum_required(VERSION 3.21)

project(AimpMcp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 19.52)
  # ponytail: CMake 4.3 still maps C++23 to /std:c++latest on MSVC; drop this once CMake knows /std:c++23
  set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "/std:c++23")
endif()
set(CMAKE_CXX_EXTENSIONS OFF)

set(AIMP_SDK_DIR "" CACHE PATH "Extracted AIMP SDK 6.00 root (the folder that holds Sources/Cpp); downloaded when empty")
if(NOT EXISTS "${AIMP_SDK_DIR}/Sources/Cpp/apiPlugin.h")
  set(_sdk "${CMAKE_BINARY_DIR}/_deps/aimp_sdk_v600")
  if(NOT EXISTS "${_sdk}/Sources/Cpp/apiPlugin.h")
    # aimp.ru republishes the SDK zip in place: check a new checksum against the SDK page before changing it.
    file(DOWNLOAD "https://aimp.ru/?do=download.file&id=35" "${_sdk}.zip"
      EXPECTED_HASH SHA256=617bcd6fba15a4d1f7f8e679b43d17d816a2e651eafec8f36043c3fab0f84c6d TLS_VERIFY ON)
    file(ARCHIVE_EXTRACT INPUT "${_sdk}.zip" DESTINATION "${_sdk}")
  endif()
  set(AIMP_SDK_DIR "${_sdk}" CACHE PATH "" FORCE)
endif()

add_library(aimp_mcp SHARED src/Plugin.cpp src/Server.cpp src/Player.cpp src/Library.cpp)
target_include_directories(aimp_mcp PRIVATE "${AIMP_SDK_DIR}/Sources/Cpp" src)
target_compile_definitions(aimp_mcp PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(aimp_mcp PRIVATE ws2_32 oleaut32 windowsapp)
# C4828: the AIMP SDK headers carry a few non-UTF-8 bytes in comments.
target_compile_options(aimp_mcp PRIVATE /W4 /permissive- /EHsc /utf-8 /wd4100 /wd4828 /bigobj /MP)
# Ship only the DLL, without the Visual C++ Redistributable.
set_property(TARGET aimp_mcp PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
