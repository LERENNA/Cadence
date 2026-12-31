cmake_minimum_required(VERSION 3.25)
project(Cadence VERSION 3.3.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT: the hook DLL is loaded into games, so it must not depend on a VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(CADENCE_BUILD_GUI   "Build the Dear ImGui desktop app" ON)
option(CADENCE_BUILD_TOOLS "Build paceprobe / rtssctl / cadencectl" ON)
option(CADENCE_BUILD_TESTS "Build unit tests" ON)
option(CADENCE_SANITIZE    "AddressSanitizer (unit tests)" OFF)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(CADENCE_BITS 64)
else()
  set(CADENCE_BITS 32)
endif()

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
                        CADENCE_VERSION="${PROJECT_VERSION}")
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus /MP
                      /wd4100  # unreferenced parameter (COM signatures)
                      /wd4324) # padding due to alignas
  # Symbols for release builds (PDB files stay next to the build, they are not shipped), so a crash
  # address from a tester can be looked up. Code generation is unchanged.
  add_compile_options("$<$<CONFIG:Release>:/Zi>")
  add_link_options("$<$<CONFIG:Release>:/DEBUG;/OPT:REF;/OPT:ICF;/PDBALTPATH:%_PDB%>")
endif()

if(CADENCE_SANITIZE)
  add_compile_options(/fsanitize=address)
  add_link_options(/INCREMENTAL:NO)
endif()

set(CADENCE_OUT ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CADENCE_OUT})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CADENCE_OUT})

function(cadence_subdir d)
  if(EXISTS ${CMAKE_SOURCE_DIR}/${d}/CMakeLists.txt)
    add_subdirectory(${d})
  endif()
endfunction()

cadence_subdir(src/core)
cadence_subdir(src/win)
cadence_subdir(src/hook)
cadence_subdir(src/inject)
if(CADENCE_BUILD_TOOLS)
  cadence_subdir(src/cli)
  cadence_subdir(src/probe)  # 32-bit build -> paceprobe32.exe (tests the WOW64 injection path)
  if(CADENCE_BITS EQUAL 64)
    cadence_subdir(src/rtssctl)
  endif()
endif()
if(CADENCE_BUILD_GUI AND CADENCE_BITS EQUAL 64)
  cadence_subdir(src/app)    # Cadence Classic, the v1 UI (cadence-classic.exe)
  cadence_subdir(src/app2)   # the main app (cadence.exe)
endif()
if(CADENCE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
