# The code of the benchmarks' three log lines in each logger: `cmake --build <dir> --target call_site_size`
# compiles each logger's calls on their own and writes call_site_size.md, a table of their size, branches and calls
set(LB_CALL_SITE_SIZE ${CMAKE_CURRENT_LIST_DIR})

if (MSVC)
    # Visual Studio's LLVM tools, beside clang-cl or under VC/Tools for cl
    get_filename_component(LB_COMPILER_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(LB_DISASSEMBLER llvm-objdump HINTS "${LB_COMPILER_DIR}" "${LB_COMPILER_DIR}/../../../../../Llvm/x64/bin"
                 "${LB_COMPILER_DIR}/../../../../../Llvm/ARM64/bin")
else ()
    set(LB_DISASSEMBLER "${CMAKE_OBJDUMP}")
endif ()

set(LB_CALL_SITE_SIZE_OUT ${CMAKE_BINARY_DIR}/call_site_size.md)
set(LB_CALL_SITE_SIZE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E rm -f ${LB_CALL_SITE_SIZE_OUT})
set(LB_CALL_SITE_SIZE_TARGETS "")

# A logger's call site as an object library, given the logger's library after SOURCE for its include directories
function(lb_call_site_size LOGGER SOURCE)
    set(TARGET_NAME call_site_size_${LOGGER})
    add_library(${TARGET_NAME} OBJECT EXCLUDE_FROM_ALL ${LB_CALL_SITE_SIZE}/${SOURCE})
    target_link_libraries(${TARGET_NAME} PRIVATE ${ARGN})
    # The leanest code: no security cookie, no stack protector, no control-flow guard instructions
    if (MSVC)
        target_compile_options(${TARGET_NAME} PRIVATE /GS- /guard:cf-)
    else ()
        target_compile_options(${TARGET_NAME} PRIVATE -fno-stack-protector)
        if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$")
            target_compile_options(${TARGET_NAME} PRIVATE -fcf-protection=none)
        elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
            target_compile_options(${TARGET_NAME} PRIVATE -mbranch-protection=none)
        endif ()
    endif ()
    list(APPEND LB_CALL_SITE_SIZE_COMMANDS COMMAND ${CMAKE_COMMAND} -DTOOL=${LB_DISASSEMBLER}
         "-DOBJECT=$<TARGET_OBJECTS:${TARGET_NAME}>" -DLOGGER=${LOGGER} -DOUT=${LB_CALL_SITE_SIZE_OUT}
         -P ${LB_CALL_SITE_SIZE}/MeasureCallSite.cmake)
    list(APPEND LB_CALL_SITE_SIZE_TARGETS ${TARGET_NAME})
    set(LB_CALL_SITE_SIZE_COMMANDS "${LB_CALL_SITE_SIZE_COMMANDS}" PARENT_SCOPE)
    set(LB_CALL_SITE_SIZE_TARGETS "${LB_CALL_SITE_SIZE_TARGETS}" PARENT_SCOPE)
endfunction()

lb_call_site_size(bte call_site_size_bte.cpp btelog_no_repeat)
target_compile_features(call_site_size_bte PRIVATE cxx_std_23)
lb_call_site_size(quill call_site_size_quill.cpp quill)
lb_call_site_size(quill_tsc_clock call_site_size_quill.cpp quill)
target_compile_definitions(call_site_size_quill_tsc_clock PRIVATE QUILL_BENCH_TSC_CLOCK)
lb_call_site_size(quill_v13 call_site_size_quill.cpp quill_v13)
foreach (LOGGER fmtlog spdlog g3log)
    if (TARGET ${LOGGER})
        lb_call_site_size(${LOGGER} call_site_size_${LOGGER}.cpp ${LOGGER})
    endif ()
endforeach ()
if (TARGET binlog)
    lb_call_site_size(ms_binlog call_site_size_ms_binlog.cpp binlog)
endif ()

add_custom_target(call_site_size ${LB_CALL_SITE_SIZE_COMMANDS}
                  COMMAND ${CMAKE_COMMAND} -E cat ${LB_CALL_SITE_SIZE_OUT} DEPENDS ${LB_CALL_SITE_SIZE_TARGETS}
                  VERBATIM)
