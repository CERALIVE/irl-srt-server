add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE ${PROJECT_SOURCE_DIR}/lib/doctest)

add_executable(sls_tests
    test_main.cpp
    test_sls_sid.cpp
    test_recycle_array.cpp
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

# Start with full process-wide budgets, independent of other logging tests.
add_executable(sls_refusal_tests test_main.cpp test_refusal_budget.cpp)
target_link_libraries(sls_refusal_tests PRIVATE sls_core doctest srt)
add_test(NAME refusal_budget COMMAND sls_refusal_tests)

# Keep the synthetic srt_bistats samples out of every other test.
add_executable(sls_reader_bytes_tests test_main.cpp test_reader_bytes.cpp)
target_link_libraries(sls_reader_bytes_tests PRIVATE sls_core doctest srt)
add_test(NAME reader_bytes COMMAND sls_reader_bytes_tests)

# Live sockets stay outside the pure unit harness.
add_executable(sls_handshake_tests test_main.cpp test_listener_handshake.cpp)
target_link_libraries(sls_handshake_tests PRIVATE sls_core doctest srt)
add_test(NAME listener_handshake COMMAND sls_handshake_tests)
set_tests_properties(listener_handshake PROPERTIES TIMEOUT 30)

add_executable(sls_listener_fallback_tests test_main.cpp test_listener_fallback.cpp)
target_link_libraries(sls_listener_fallback_tests PRIVATE sls_core doctest srt)
target_link_options(sls_listener_fallback_tests PRIVATE "LINKER:--wrap=srt_listen_callback")
add_test(NAME listener_fallback COMMAND sls_listener_fallback_tests)
set_tests_properties(listener_fallback PROPERTIES TIMEOUT 30)

add_executable(sls_pusher_tests test_main.cpp test_pusher_connect.cpp)
target_link_libraries(sls_pusher_tests PRIVATE sls_core doctest srt)
add_test(NAME pusher_connect COMMAND sls_pusher_tests)
set_tests_properties(pusher_connect PROPERTIES TIMEOUT 30)

add_executable(sls_client_tests test_main.cpp test_client_recording.cpp)
target_link_libraries(sls_client_tests PRIVATE sls_core doctest srt)
add_test(NAME client_recording COMMAND sls_client_tests)
set_tests_properties(client_recording PROPERTIES TIMEOUT 30)

# Keep write fault injection out of the live socket tests.
add_executable(sls_recording_tests test_main.cpp test_recording_file_io.cpp)
target_link_libraries(sls_recording_tests PRIVATE sls_core doctest srt)
target_link_options(sls_recording_tests PRIVATE "LINKER:--wrap=write")
function(recording_test name prefix)
    add_test(NAME client_${name} COMMAND sls_recording_tests "--test-case=${prefix}*")
    set_tests_properties(client_${name} PROPERTIES TIMEOUT 30 FAIL_REGULAR_EXPRESSION "test cases: +0 +\\|")
endfunction()
recording_test(eintr_short_3948_to_1504 "capture replaces")
recording_test(replace_and_short_write "short write")
recording_test(failed_writes "capture and")
recording_test(playback_1_to_14_ts "timestamp cache")
recording_test(bad_timestamp_cache "existing cache")
recording_test(loop_path_swap "loop stays")
recording_test(cli_errors_eof_sigint "recording CLI")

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

# The server's own entry point, renamed, with its manager starts scripted by the
# test. SRT, logging setup and the HTTP bind are stubbed, so nothing listens.
add_library(sls_server_entry OBJECT ${PROJECT_SOURCE_DIR}/src/srt-live-server.cpp)
target_compile_definitions(sls_server_entry PRIVATE main=pid_startup)
target_link_libraries(sls_server_entry PRIVATE sls_core)
add_executable(sls_pid_file_tests test_pid_file_io.cpp)
target_link_libraries(sls_pid_file_tests PRIVATE sls_server_entry sls_core srt)
target_link_options(sls_pid_file_tests PRIVATE
    "LINKER:--wrap=write" "LINKER:--wrap=close" "LINKER:--wrap=bind"
    "LINKER:--wrap=_ZN7CSLSSrt11libsrt_initEv"
    "LINKER:--wrap=_ZN7CSLSSrt13libsrt_uninitEv"
    "LINKER:--wrap=_Z17initialize_loggerv"
    "LINKER:--wrap=_Z22sls_log_drain_for_exitv"
    "LINKER:--wrap=_ZN11CSLSManager5startEv")
add_test(NAME pid_file COMMAND sls_pid_file_tests)
set_tests_properties(pid_file PROPERTIES TIMEOUT 30)

# SRT caller driven by the e2e scripts: readers sharing one UDP port, and
# handshake floods. Test tooling only; never installed.
add_executable(sls_e2e_reader e2e/sls_e2e_reader.cpp)
target_link_libraries(sls_e2e_reader PRIVATE srt Threads::Threads)
