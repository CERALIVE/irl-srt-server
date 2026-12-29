add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE ${PROJECT_SOURCE_DIR}/lib/doctest)

add_executable(sls_tests
    test_main.cpp
    test_sls_sid.cpp
    test_recycle_array.cpp
    test_auth_reject_cache.cpp
    test_bitrate_limit.cpp
    test_idle.cpp
    test_push_url.cpp
    test_ip_acl.cpp
    test_ts_parser.cpp
    test_timecode.cpp
    test_map_data.cpp
    test_log_rate_limiter.cpp
    test_player_registry.cpp
    test_log_redact.cpp
    test_log_pipeline.cpp
    test_generation_set.cpp
    test_dispatch.cpp
    test_conf_release.cpp
    test_worker_retire.cpp
    test_thread_races.cpp
    test_player_key_conf.cpp
)
target_link_libraries(sls_tests PRIVATE sls_core doctest srt)
add_test(NAME unit COMMAND sls_tests)

# Keep the synthetic srt_bistats samples out of every other test.
add_executable(sls_reader_bytes_tests test_main.cpp test_reader_bytes.cpp)
target_link_libraries(sls_reader_bytes_tests PRIVATE sls_core doctest srt)
add_test(NAME reader_bytes COMMAND sls_reader_bytes_tests)

# Live sockets stay outside the pure unit harness.
add_executable(sls_pusher_tests test_main.cpp test_pusher_connect.cpp)
target_link_libraries(sls_pusher_tests PRIVATE sls_core doctest srt)
add_test(NAME pusher_connect COMMAND sls_pusher_tests)
set_tests_properties(pusher_connect PROPERTIES TIMEOUT 30)

add_executable(sls_dualstack_tests test_main.cpp test_dualstack_publisher.cpp)
target_link_libraries(sls_dualstack_tests PRIVATE sls_core doctest srt)
add_test(NAME dualstack_publisher COMMAND sls_dualstack_tests)
set_tests_properties(dualstack_publisher PROPERTIES TIMEOUT 60)

add_executable(sls_goodbye_tests test_main.cpp test_publisher_goodbye.cpp)
target_link_libraries(sls_goodbye_tests PRIVATE sls_core doctest srt)
add_test(NAME publisher_goodbye COMMAND sls_goodbye_tests)
set_tests_properties(publisher_goodbye PROPERTIES TIMEOUT 120)

add_executable(sls_worker_wait_tests test_main.cpp test_worker_never_waits.cpp)
target_link_libraries(sls_worker_wait_tests PRIVATE sls_core doctest srt)
# Observe the manager's real listeners and inject one failed pop in this test only.
target_link_options(sls_worker_wait_tests PRIVATE
    "LINKER:--wrap=srt_listen_callback" "LINKER:--wrap=srt_accept"
    "LINKER:--wrap=srt_getlasterror" "LINKER:--wrap=srt_getlasterror_str")
add_test(NAME worker_never_waits COMMAND sls_worker_wait_tests)
set_tests_properties(worker_never_waits PROPERTIES TIMEOUT 60)

# SRT caller driven by the e2e scripts: readers sharing one UDP port, and
# handshake floods. Test tooling only; never installed.
add_executable(sls_e2e_reader e2e/sls_e2e_reader.cpp)
target_link_libraries(sls_e2e_reader PRIVATE srt Threads::Threads)
