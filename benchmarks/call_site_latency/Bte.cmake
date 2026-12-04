# bte's LOG (bte/, on the Quill fork in third_party/quill_bte) without its repeat count, which no other logger has
foreach (BENCH int_int_double int_int_largestr int_int_literal)
    string(TOUPPER ${BENCH} BENCH_DEFINE)
    set(TARGET_NAME benchmark_bte_call_site_latency_${BENCH})
    add_executable(${TARGET_NAME} ${CMAKE_CURRENT_LIST_DIR}/benchmark_bte_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE})
    target_compile_features(${TARGET_NAME} PRIVATE cxx_std_23)
    target_link_libraries(${TARGET_NAME} PRIVATE btelog_no_repeat)
endforeach ()
