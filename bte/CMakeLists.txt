cmake_minimum_required(VERSION 3.28)
project(bte_logger CXX)

# backtest-engine's logger as tools/sync_bte.py copies it, with its tests, on its own; log_stress lives here
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(THIRD_PARTY ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)

find_package(Threads REQUIRED)

function(bte_log_library NAME)
    add_library(${NAME} STATIC
        src/AsyncLog.cpp
        src/date_utc.cpp
        src/DestructionManager.cpp
        src/FmtArgs.cpp
        src/SyncLog.cpp
        src/format.cpp
        src/log.cpp
        src/logfmt.cpp
        src/logfmt_async.cpp
        src/sysutil.cpp
        src/time.cpp
        src/time_tsc.cpp
        src/vlog.cpp
    )
    if (WIN32)
        target_sources(${NAME} PRIVATE src/GetProcAddr.cpp)
        # As backtest-engine builds: without WIN32_LEAN_AND_MEAN, windows.h makes names such as `small` macros
        target_compile_definitions(${NAME} PUBLIC NOMINMAX= WIN32_LEAN_AND_MEAN= _CRT_SECURE_NO_WARNINGS=
                                   _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    endif()
    target_compile_features(${NAME} PUBLIC cxx_std_23)
    target_include_directories(${NAME} PUBLIC src ${THIRD_PARTY}/quill_bte/include ${THIRD_PARTY}/int128/include)
    if (MSVC)
        target_compile_options(${NAME} PUBLIC /Zc:preprocessor /bigobj /utf-8)
    else()
        target_compile_options(${NAME} PUBLIC -Wall)
        target_compile_definitions(${NAME} PUBLIC _GNU_SOURCE)
        target_link_libraries(${NAME} PUBLIC Threads::Threads)
    endif()
endfunction()

bte_log_library(btelog)
# The benchmarks' logger: without counting repeated lines, which the other loggers do not do
bte_log_library(btelog_no_repeat)
target_compile_definitions(btelog_no_repeat PUBLIC DISABLE_LOG_REPEAT_CHECK)
set_target_properties(btelog_no_repeat PROPERTIES EXCLUDE_FROM_ALL TRUE)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
add_subdirectory(${THIRD_PARTY}/googletest googletest EXCLUDE_FROM_ALL)
add_executable(bte_log_tests
    testmain.cpp
    src/test/LogCrashTest.cpp
    src/test/LogEarlyInit.cpp
    src/test/LogTest.cpp
)
target_include_directories(bte_log_tests PRIVATE src/test)
target_link_libraries(bte_log_tests PRIVATE btelog gtest)

# An optimized build fails when a LOG call site makes a call (src/test/LogCallSiteCheck.cmake)
add_library(log_call_sites OBJECT src/test/LogCallSites.cpp)
target_link_libraries(log_call_sites PRIVATE btelog)
target_sources(bte_log_tests PRIVATE $<TARGET_OBJECTS:log_call_sites>)
if (NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT CMAKE_CXX_FLAGS MATCHES "sanitize")
    # Without the compiler's stack checks, every call a LOG site makes is LOG's own
    if (MSVC)
        target_compile_options(log_call_sites PRIVATE /GS-)
        # Visual Studio's LLVM tools, beside clang-cl or under VC/Tools for cl
        get_filename_component(COMPILER_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
        find_program(LOG_DISASSEMBLER llvm-objdump HINTS "${COMPILER_DIR}"
                     "${COMPILER_DIR}/../../../../../Llvm/x64/bin" "${COMPILER_DIR}/../../../../../Llvm/ARM64/bin")
    else()
        target_compile_options(log_call_sites PRIVATE -fno-stack-protector)
        set(LOG_DISASSEMBLER "${CMAKE_OBJDUMP}")
    endif()
    if (LOG_DISASSEMBLER)
        add_custom_command(TARGET bte_log_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DTOOL=${LOG_DISASSEMBLER}" "-DOBJECT=$<TARGET_OBJECTS:log_call_sites>"
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/src/test/LogCallSiteCheck.cmake
            COMMENT "Checking that LOG call sites call nothing on their fast path")
    else()
        message(WARNING "No llvm-objdump: the LOG call sites go unchecked")
    endif()
endif()

# An optimized build fails when a log call links code it does not need (src/test/LogSizeCheck.cmake)
if (NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT CMAKE_CXX_FLAGS MATCHES "sanitize")
    add_executable(log_size_printf src/test/LogSizePrintf.cpp)
    add_executable(log_size_llog src/test/LogSizeLlog.cpp)
    add_executable(log_size_log src/test/LogSizeLog.cpp)
    add_executable(log_size_llog_fmt src/test/LogSizeLlogFmt.cpp)
    add_executable(log_size_log_fmt src/test/LogSizeLogFmt.cpp)
    add_executable(log_size_vlog_one src/test/LogSizeVlogOne.cpp)
    add_executable(log_size_vlog_many src/test/LogSizeVlogMany.cpp)
    foreach (target log_size_llog log_size_log log_size_llog_fmt log_size_log_fmt log_size_vlog_one log_size_vlog_many)
        target_link_libraries(${target} PRIVATE btelog)
    endforeach()
    add_dependencies(log_size_log_fmt log_size_printf log_size_llog log_size_log log_size_llog_fmt log_size_vlog_one
                     log_size_vlog_many)
    add_dependencies(bte_log_tests log_size_log_fmt)
    add_custom_command(TARGET log_size_log_fmt POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DPRINTF=$<TARGET_FILE:log_size_printf>" "-DLLOG=$<TARGET_FILE:log_size_llog>"
                "-DLOG=$<TARGET_FILE:log_size_log>" "-DLLOG_FMT=$<TARGET_FILE:log_size_llog_fmt>"
                "-DLOG_FMT=$<TARGET_FILE:log_size_log_fmt>" "-DVLOG_ONE=$<TARGET_FILE:log_size_vlog_one>"
                "-DVLOG_MANY=$<TARGET_FILE:log_size_vlog_many>"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/src/test/LogSizeCheck.cmake
        COMMENT "Checking that LLOG links far less than LOG")
endif()

add_executable(log_stress log_stress.cpp src/random.cpp)
target_include_directories(log_stress PRIVATE src/test)
target_link_libraries(log_stress PRIVATE btelog)

# Built by clock.yml only
add_executable(clock_drift EXCLUDE_FROM_ALL clock_drift.cpp)
target_link_libraries(clock_drift PRIVATE btelog)
if (WIN32)
    target_link_libraries(clock_drift PRIVATE ws2_32)
endif()
