# Included in place of benchmarks/ under LB_MINIMAL: the call site latency of quill (vendored) and fmtlog
set(LB_CALL_SITE ${CMAKE_CURRENT_LIST_DIR})

foreach (BENCH int_int_double int_int_largestr)
    string(TOUPPER ${BENCH} BENCH_DEFINE)

    set(TARGET_NAME benchmark_quill_unbounded_call_site_latency_${BENCH})
    add_executable(${TARGET_NAME} ${LB_CALL_SITE}/benchmark_quill_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE} QUILL_ENABLE_IMMEDIATE_FLUSH=0)
    target_link_libraries(${TARGET_NAME} PRIVATE quill)

    if (TARGET fmtlog)
        set(TARGET_NAME benchmark_fmtlog_call_site_latency_${BENCH})
        add_executable(${TARGET_NAME} ${LB_CALL_SITE}/benchmark_fmtlog_call_site_latency.cpp)
        target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE})
        target_link_libraries(${TARGET_NAME} PRIVATE fmtlog Threads::Threads)
    endif ()
endforeach ()
