cmake_minimum_required(VERSION 3.20)
project(VideoCoverPortable LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static MSVC runtime: the portable build does not depend on a separately
# installed Visual C++ Redistributable for this project's own C++ runtime.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(PORTABLE_STAGE "${CMAKE_BINARY_DIR}/stage/VideoCover")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PORTABLE_STAGE}")
foreach(cfg Debug Release RelWithDebInfo MinSizeRel)
  string(TOUPPER "${cfg}" CFG_UPPER)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${CFG_UPPER} "${PORTABLE_STAGE}")
endforeach()

add_executable(VideoCover WIN32 main.cpp)
target_link_libraries(VideoCover PRIVATE gdiplus comdlg32 shell32 ole32 comctl32 advapi32 uuid)
target_compile_definitions(VideoCover PRIVATE UNICODE _UNICODE)
if(MSVC)
  target_compile_options(VideoCover PRIVATE /utf-8)
endif()

add_subdirectory(shell_extension)
