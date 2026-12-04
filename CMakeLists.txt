cmake_minimum_required(VERSION 3.16)
project(logger_benchmarks LANGUAGES CXX)

set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
if(POLICY CMP0074)
    cmake_policy(SET CMP0074 NEW)
endif()
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 OLD)
endif()
set(CMAKE_POLICY_DEFAULT_CMP0074 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0167 OLD)

include(CheckCXXSourceCompiles)
# The x86 flags only for a compiler that targets x86: 64-bit, or 32-bit with MSVC
check_cxx_source_compiles("#if !defined(__x86_64__) && !defined(_M_X64) && !defined(_M_IX86)
#error the compiler does not target x86
#endif
int main() { return 0; }" LB_X86)

# set(CMAKE_CXX_FLAGS "-m64 -march=native" CACHE STRING "" FORCE)
if (MSVC)
    # The static runtime and AVX2, as backtest-engine's common.lib is built
    if (LB_X86)
        set(CMAKE_CXX_FLAGS "/EHsc /arch:AVX2" CACHE STRING "" FORCE)
    else ()
        set(CMAKE_CXX_FLAGS "/EHsc" CACHE STRING "" FORCE)
    endif ()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # spdlog's bundled fmt requires it
    add_compile_options(/utf-8)
elseif (LB_X86)
    set(CMAKE_CXX_FLAGS "-m64 -march=x86-64-v3" CACHE STRING "" FORCE)
endif ()

set(CMAKE_VERBOSE_MAKEFILE TRUE CACHE BOOL "Verbose output" FORCE)
set(BUILD_SHARED_LIBS "OFF")

#-------------------------------------------------------------------------------------------------------
# Set default build to release
#-------------------------------------------------------------------------------------------------------
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build" FORCE)
endif ()

#---------------------------------------------------------------------------------------
# Compiler config
#---------------------------------------------------------------------------------------
if (NOT CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif ()

#-------------------------------------------------------------------------------------------------------
# Required Packages
#-------------------------------------------------------------------------------------------------------
find_package(Threads REQUIRED)

include(cmake/ThirdPartyDependencies.cmake)

#---------------------------------------------------------------------------------------
# Subdirectories
#-------------------------------------------------------------------------------------------------------
# Only quill and fmtlog (with fmt), for comparing them with bte's LOG without the other loggers
option(LB_MINIMAL "Configure only fmt, quill and fmtlog" OFF)
# backtest-engine's checkout and a CMake build of it (libcommon.a), for the side programs that need the engine's code
set(BTE_DIR "" CACHE PATH "backtest-engine checkout")
set(BTE_BUILD_DIR "" CACHE PATH "backtest-engine CMake build directory holding libcommon.a")
# A machine with fewer than 6 cores: "BENCH_BACKEND_CPU=1;BENCH_ONE_THREAD"
set(LB_BENCH_DEFINITIONS "" CACHE STRING "Compile definitions for every benchmark")
add_compile_definitions(${LB_BENCH_DEFINITIONS})
# Off: no Boost download and b2 build, which take long and fail on Windows; its benchmarks are then not built
option(LB_BOOST_LOG "Configure Boost.Log" ON)

# Loggers that read the TSC with x86 instructions only, fmtlog through MSVC's __rdtsc; their benchmarks need the target
if (LB_MINIMAL)
    logger_benchmarks_add_fmt()
    add_subdirectory(quill)
    if (LB_X86 OR NOT MSVC)
        logger_benchmarks_add_fmtlog()
    endif ()
else ()
    logger_benchmarks_add_spdlog()
    logger_benchmarks_add_fmt()
    add_subdirectory(quill)
    logger_benchmarks_add_iyengar_nanolog()
    if (LB_X86)
        logger_benchmarks_add_reckless()
        logger_benchmarks_add_platformlab_nanolog()
    endif ()
    logger_benchmarks_add_g3log()
    logger_benchmarks_add_binlog()
    if (LB_X86 OR NOT MSVC)
        logger_benchmarks_add_fmtlog()
    endif ()
    if (LB_X86)
        logger_benchmarks_add_xtr()
    endif ()
    logger_benchmarks_add_bqlog()
    if (LB_BOOST_LOG)
        logger_benchmarks_add_boost_log()
    endif ()
endif ()

if (LB_MINIMAL)
    include(benchmarks/call_site_latency/Minimal.cmake)
else ()
    add_subdirectory(benchmarks)
endif ()
# bte's LOG as tools/sync_bte.py copies it, on the Quill fork in third_party/quill_bte
add_subdirectory(bte EXCLUDE_FROM_ALL)
include(benchmarks/call_site_latency/Bte.cmake)
# Upstream Quill v13.0.0, to compare with v14.0.0 in quill/
add_library(quill_v13 INTERFACE)
target_include_directories(quill_v13 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/quill_v13/include)
target_link_libraries(quill_v13 INTERFACE Threads::Threads)
include(benchmarks/call_site_latency/QuillV13.cmake)
include(benchmarks/first_log/FirstLog.cmake)
include(benchmarks/call_site_size/CallSiteSize.cmake)
