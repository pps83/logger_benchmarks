# Upstream Quill v13.0.0 (third_party/quill_v13), to compare with v14.0.0 in quill/
foreach (BENCH int_int_double int_int_largestr int_int_literal)
    string(TOUPPER ${BENCH} BENCH_DEFINE)
    set(TARGET_NAME benchmark_quill_v13_unbounded_call_site_latency_${BENCH})
    add_executable(${TARGET_NAME} ${CMAKE_CURRENT_LIST_DIR}/benchmark_quill_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE} QUILL_ENABLE_IMMEDIATE_FLUSH=0)
    target_link_libraries(${TARGET_NAME} PRIVATE quill_v13)
endforeach ()
