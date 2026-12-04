# ------- #
set(TARGET_NAME benchmark_quill_with_functions_unbounded_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_with_functions_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_with_functions_unbounded_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_with_functions_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

# ------- #
set(TARGET_NAME benchmark_quill_unbounded_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_unbounded_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_unbounded_call_site_latency_vector_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

# ------- #
set(TARGET_NAME benchmark_quill_bounded_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_bounded_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_bounded_call_site_latency_vector_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

# ------- #
set(TARGET_NAME benchmark_quill_bounded_call_site_latency_int_int_double_huge_pages)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_USE_HUGE_PAGES QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_bounded_call_site_latency_int_int_largestr_huge_pages)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_USE_HUGE_PAGES QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

set(TARGET_NAME benchmark_quill_bounded_call_site_latency_vector_largestr_huge_pages)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_quill_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR QUILL_USE_BOUNDED_DROPPING_QUEUE QUILL_USE_HUGE_PAGES QUILL_ENABLE_IMMEDIATE_FLUSH=0)
target_link_libraries(${TARGET_NAME} PRIVATE quill)

# ------- #
# platform lab
if (TARGET platformlab_nanolog)
    set(TARGET_NAME benchmark_platformlab_call_site_latency_int_int_double)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_platformlab_nanolog_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
    target_link_libraries(${TARGET_NAME} PRIVATE platformlab_nanolog rt Threads::Threads)

    set(TARGET_NAME benchmark_platformlab_call_site_latency_int_int_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_platformlab_nanolog_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE platformlab_nanolog rt Threads::Threads)
endif ()

# Iyengar NanoLog
set(TARGET_NAME benchmark_iyengar_nanolog_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_iyengar_nanolog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE IyengarNanoLog Threads::Threads)

set(TARGET_NAME benchmark_iyengar_nanolog_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_iyengar_nanolog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE IyengarNanoLog Threads::Threads)

# Reckless
if (TARGET reckless)
    set(TARGET_NAME benchmark_reckless_call_site_latency_int_int_double)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_reckless_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
    target_link_libraries(${TARGET_NAME} PRIVATE reckless Threads::Threads)

    set(TARGET_NAME benchmark_reckless_call_site_latency_int_int_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_reckless_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE reckless Threads::Threads)
endif ()

# spdlog
set(TARGET_NAME benchmark_spdlog_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_spdlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE spdlog Threads::Threads)

set(TARGET_NAME benchmark_spdlog_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_spdlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE spdlog Threads::Threads)

set(TARGET_NAME benchmark_spdlog_call_site_latency_int_vector_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_spdlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE spdlog Threads::Threads)

# g3log
set(TARGET_NAME benchmark_g3log_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_g3log_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE g3log)

set(TARGET_NAME benchmark_g3log_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_g3log_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE g3log)

# ms binlog
set(TARGET_NAME benchmark_ms_binlog_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_ms_binlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE binlog Threads::Threads)

set(TARGET_NAME benchmark_ms_binlog_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_ms_binlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE binlog Threads::Threads)

set(TARGET_NAME benchmark_ms_binlog_call_site_latency_int_vector_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_ms_binlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE binlog Threads::Threads)

# fmtlog
if (TARGET fmtlog)
    set(TARGET_NAME benchmark_fmtlog_call_site_latency_int_int_double)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_fmtlog_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
    target_link_libraries(${TARGET_NAME} PRIVATE fmtlog Threads::Threads)

    set(TARGET_NAME benchmark_fmtlog_call_site_latency_int_int_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_fmtlog_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE fmtlog Threads::Threads)

    set(TARGET_NAME benchmark_fmtlog_call_site_latency_int_vector_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_fmtlog_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE fmtlog Threads::Threads)
endif ()

# xtr
if (TARGET xtr)
    set(TARGET_NAME benchmark_xtr_call_site_latency_int_int_double)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_xtr_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
    target_link_libraries(${TARGET_NAME} PRIVATE xtr Threads::Threads)

    set(TARGET_NAME benchmark_xtr_call_site_latency_int_int_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_xtr_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE xtr Threads::Threads)

    set(TARGET_NAME benchmark_xtr_call_site_latency_int_vector_largestr)
    add_executable(${TARGET_NAME})
    target_sources(${TARGET_NAME} PRIVATE benchmark_xtr_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR)
    target_link_libraries(${TARGET_NAME} PRIVATE xtr Threads::Threads)
endif ()

# bqlog
set(TARGET_NAME benchmark_bqlog_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_bqlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE bqlog Threads::Threads)

set(TARGET_NAME benchmark_bqlog_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_bqlog_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE bqlog Threads::Threads)

# Boost.Log
if (TARGET boost_log)
set(TARGET_NAME benchmark_boost_log_call_site_latency_int_int_double)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_boost_log_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_DOUBLE)
target_link_libraries(${TARGET_NAME} PRIVATE boost_log Threads::Threads)

set(TARGET_NAME benchmark_boost_log_call_site_latency_int_int_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_boost_log_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_INT_INT_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE boost_log Threads::Threads)

set(TARGET_NAME benchmark_boost_log_call_site_latency_int_vector_largestr)
add_executable(${TARGET_NAME})
target_sources(${TARGET_NAME} PRIVATE benchmark_boost_log_call_site_latency.cpp)
target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_VECTOR_LARGESTR)
target_link_libraries(${TARGET_NAME} PRIVATE boost_log Threads::Threads)
endif ()

# Upstream's line with a string literal in place of the double, in the loggers the README compares
foreach (BENCH int_int_literal)
    string(TOUPPER ${BENCH} BENCH_DEFINE)
    set(TARGET_NAME benchmark_quill_unbounded_call_site_latency_${BENCH})
    add_executable(${TARGET_NAME} benchmark_quill_call_site_latency.cpp)
    target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE} QUILL_ENABLE_IMMEDIATE_FLUSH=0)
    target_link_libraries(${TARGET_NAME} PRIVATE quill)
    foreach (LOGGER spdlog g3log ms_binlog fmtlog)
        set(LIBRARY ${LOGGER})
        if (LOGGER STREQUAL "ms_binlog")
            set(LIBRARY binlog)
        endif ()
        if (TARGET ${LIBRARY})
            set(TARGET_NAME benchmark_${LOGGER}_call_site_latency_${BENCH})
            add_executable(${TARGET_NAME} benchmark_${LOGGER}_call_site_latency.cpp)
            target_compile_definitions(${TARGET_NAME} PRIVATE BENCH_${BENCH_DEFINE})
            target_link_libraries(${TARGET_NAME} PRIVATE ${LIBRARY} Threads::Threads)
        endif ()
    endforeach ()
endforeach ()
