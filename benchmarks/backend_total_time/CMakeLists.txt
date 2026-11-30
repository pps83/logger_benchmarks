add_executable(BENCHMARK_quill_backend_total_time quill_backend_total_time.cpp)
target_link_libraries(BENCHMARK_quill_backend_total_time quill fmt::fmt)

add_executable(BENCHMARK_quill_with_functions_backend_total_time quill_with_functions_backend_total_time.cpp)
target_link_libraries(BENCHMARK_quill_with_functions_backend_total_time quill fmt::fmt)

if (TARGET fmtlog)
    add_executable(BENCHMARK_fmtlog_backend_total_time fmtlog_backend_total_time.cpp)
    target_link_libraries(BENCHMARK_fmtlog_backend_total_time fmtlog fmt::fmt)
endif ()

add_executable(BENCHMARK_spdlog_backend_total_time spdlog_backend_total_time.cpp)
target_link_libraries(BENCHMARK_spdlog_backend_total_time spdlog fmt::fmt Threads::Threads)

if (TARGET xtr)
    add_executable(BENCHMARK_xtr_backend_total_time xtr_backend_total_time.cpp)
    #find_package(PkgConfig REQUIRED)
    #pkg_check_modules(LIBURING REQUIRED liburing)
    target_link_libraries(BENCHMARK_xtr_backend_total_time xtr fmt::fmt Threads::Threads ${LIBURING_LIBRARIES})
endif ()

add_executable(BENCHMARK_ms_binlog_backend_total_time ms_binlog_backend_total_time.cpp)
target_link_libraries(BENCHMARK_ms_binlog_backend_total_time binlog fmt::fmt)

if (TARGET reckless)
    add_executable(BENCHMARK_reckless_backend_total_time reckless_backend_total_time.cpp)
    target_link_libraries(BENCHMARK_reckless_backend_total_time reckless fmt::fmt)
endif ()

add_executable(BENCHMARK_iyengar_nanolog_backend_total_time iyengar_nanolog_backend_total_time.cpp)
target_link_libraries(BENCHMARK_iyengar_nanolog_backend_total_time IyengarNanoLog fmt::fmt)

if (TARGET platformlab_nanolog)
    add_executable(BENCHMARK_nanolog_backend_total_time nanolog_backend_total_time.cpp)
    target_link_libraries(BENCHMARK_nanolog_backend_total_time platformlab_nanolog fmt::fmt)
endif ()

add_executable(BENCHMARK_bqlog_backend_total_time bqlog_backend_total_time.cpp)
target_link_libraries(BENCHMARK_bqlog_backend_total_time bqlog fmt::fmt)

add_executable(BENCHMARK_bqlog_binary_backend_total_time bqlog_binary_backend_total_time.cpp)
target_link_libraries(BENCHMARK_bqlog_binary_backend_total_time bqlog fmt::fmt)

if (TARGET boost_log)
    add_executable(BENCHMARK_boost_log_backend_total_time boost_log_backend_total_time.cpp)
    target_link_libraries(BENCHMARK_boost_log_backend_total_time boost_log fmt::fmt)
endif ()
