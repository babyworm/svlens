add_executable(svlens-tests
    TestUtils.cpp
    test_width_checker.cpp
    test_type_checker.cpp
    test_dangling_checker.cpp
    test_synthesizability_checker.cpp
    test_undriven_checker.cpp
    test_protocol_checker.cpp
    test_convention_checker.cpp
    test_checker_runner.cpp
    test_waiver_filter.cpp
    test_common_cli.cpp
    test_cli_parsers.cpp
    test_cdc_clock_database.cpp
    test_cdc_ast_utils.cpp
    test_cdc_bit_model.cpp
    test_cdc_schedule.cpp
    test_cdc_clock_tree.cpp
    test_cdc_ff_classifier.cpp
    test_cdc_filelist.cpp
    test_cdc_edge_cases.cpp
    test_cdc_sdc_parser.cpp
    test_cdc_connectivity_crossing.cpp
    test_cdc_sync_verifier.cpp
    test_cdc_waiver.cpp
    test_cdc_clock_yaml.cpp
    test_cdc_report_generator.cpp
    test_conn_runner.cpp
    test_cdc_runner.cpp
    test_clock_database.cpp
    test_clock_tree.cpp
    test_clock_yaml.cpp
    test_connectivity_and_crossing.cpp
    test_corner_cases.cpp
    test_coverage_gaps.cpp
    test_edge_cases.cpp
    test_ff_classifier.cpp
    test_fifo_depth.cpp
    test_filelist.cpp
    test_final_features.cpp
    test_golden_reference.cpp
    test_integration_fixtures.cpp
    test_inter_module_e2e.cpp
    test_issue_fixes.cpp
    test_phase2_hierarchy.cpp
    test_phase3_advanced.cpp
    test_phase4_usability.cpp
    test_remaining_features.cpp
    test_report_generator.cpp
    test_sdc_parser.cpp
    test_spyglass_rules.cpp
    test_sync_patterns.cpp
    test_sync_verifier.cpp
    test_reports.cpp
    test_compilation_session.cpp
    test_extractor.cpp
    test_connection_filters.cpp
    test_fixture_resolution.cpp
    test_integration_advanced.cpp
    test_dot_report.cpp
    test_html_report.cpp
    test_rtl_context.cpp
    test_graph_diff.cpp
    test_expect_checker.cpp
    test_clock_reset.cpp
    test_interface_grouper.cpp
    test_trace_engine.cpp
    test_analysis_engine.cpp
    test_glob_util.cpp
    test_conn_runner_utils.cpp
)
target_link_libraries(svlens-tests PRIVATE svlens-conn-lib svlens-cdc-lib Catch2::Catch2WithMain)
target_compile_definitions(svlens-tests PRIVATE
    TEST_SV_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sv"
    TEST_CDC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/cdc/basic"
    TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    SOURCE_DIR="${CMAKE_SOURCE_DIR}")
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/test_waivers.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/waiver_integration.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/expected_conn.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/sv DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/basic DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/golden DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
include(CTest)
include(Catch)
# Shell tests run through bash explicitly: a checkout or squash that
# drops the executable bit must not turn into CTest "Permission denied"
# failures (PR #17 lost 100755 on three scripts that way).
find_program(BASH_EXECUTABLE bash REQUIRED)
# Release and sanitizer jobs can run the same report test concurrently.
# Keep their temporary report names in separate build directories.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tmp")
catch_discover_tests(svlens-tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}/tmp")
add_test(NAME integration_shell
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_integration.sh $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME integration_svlens
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_svlens_integration.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME integration_cdc_golden
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_golden.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME install_smoke
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_install_smoke.sh
            $<TARGET_FILE:svlens>
            ${CMAKE_BINARY_DIR}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(install_smoke PROPERTIES RUN_SERIAL TRUE)

add_test(NAME help_contract
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_help_contract.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME schema_contract
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_schema_contract.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_determinism
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_determinism.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_features
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_features.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_errors
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_errors.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_normalization
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_normalization.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_source_loc
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_source_loc.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_lhs_concat_for_loop
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_lhs_concat_for_loop.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME report_convert
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/tests
            -p test_report_convert.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME cdc_diagnostics
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_diagnostics.py $<TARGET_FILE:svlens>)

add_test(NAME conn_diagnostics
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_diagnostics.py $<TARGET_FILE:svlens>)

add_test(NAME gui_launch
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_gui.py $<TARGET_FILE:svlens>)
add_test(NAME gui_picker
    COMMAND python3 -BI ${CMAKE_CURRENT_SOURCE_DIR}/test_gui_launcher.py)

add_test(NAME agent_connections
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_agent_connections.py $<TARGET_FILE:svlens>)

add_test(NAME agent_review_score
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/agent_review/test_score.py)

add_test(NAME python_api
    COMMAND ${CMAKE_COMMAND} -E env "SVLENS_BINARY=$<TARGET_FILE:svlens>"
            python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/python/tests
            -p test_api.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME cross_references
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cross_references.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME user_rules
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_user_rules.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: frontend ---
add_test(NAME frontend_inputs
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_frontend_inputs.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: conn ---
add_test(NAME conn_ff_trace
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_ff_trace.py $<TARGET_FILE:svlens>)
add_test(NAME conn_lane_dependencies
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_lane_dependencies.py $<TARGET_FILE:svlens>)
add_test(NAME conn_bit_paths
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_bit_paths.py $<TARGET_FILE:svlens>)
foreach(check clock_rules clock_constraints reset_rules reconvergence payload_hold delivery mailbox_controls hold_bits hold_ram hold_vcd interfaces)
    add_test(NAME cdc_${check}
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_${check}.py $<TARGET_FILE:svlens>)
endforeach()
add_test(NAME cdc_data_hold_score
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/data_hold/test_score.py)
add_test(NAME cdc_data_hold_labels
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/data_hold/test_labels.py)
add_test(NAME cdc_route_evidence
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_routes.py $<TARGET_FILE:svlens>)
# More than the default 1500 s for unoptimized and sanitizer builds on slow machines.
set_tests_properties(cdc_route_evidence PROPERTIES TIMEOUT 3000)
add_test(NAME cdc_index_read_score
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/cdc_structural/routes/index_reads/test_score_reads.py)
add_test(NAME cdc_earlgrey_pin_score
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/opentitan/test_score_pins.py)
add_test(NAME cdc_usb_capture_windows
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/hold_usb_clocks)
add_test(NAME cdc_usb_ast_clocks
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/hold_usb_ast)
add_test(NAME cdc_flash_completion
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/hold_flash_completion)
add_test(NAME cdc_flash_write_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/flash_write)
add_test(NAME cdc_dual_write_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/dual_write)
add_test(NAME cdc_ram_read_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/ram_read)
add_test(NAME cdc_masked_ram_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/masked_ram)
add_test(NAME cdc_icache_write_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/icache_write)
add_test(NAME cdc_cpu_capture_controls
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/hold_cpu_controls)
add_test(NAME cdc_arbiter_control_pins
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/bench/opentitan/arbiter_control)
add_test(NAME cdc_task_bounded
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_task_bounded.py $<TARGET_FILE:svlens>)
add_test(NAME cdc_boundaries
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_boundaries.py $<TARGET_FILE:svlens>)

# Each case runs both the reported structure and its controls.
function(add_cdc_pairs suite)
    string(TOLOWER "${suite}" script)
    foreach(case IN LISTS ARGN)
        add_test(NAME cdc_pair_${case}
            COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/cdc/paired/${script}.py
                    $<TARGET_FILE:svlens> ${suite}.test_${case})
    endforeach()
endfunction()
add_cdc_pairs(Crossings
    two_ff__async_reset_from_src handshake__ack_clock_swap gray_fifo__gray_clock_swap
    handshake__req_comb_before gray_fifo__gray_one_ff
    pulse__no_toggle reset_sync__one_ff_async_reset reset_sync__fanout_direct_async
    hier_chain__skip_domain_b hier_chain__wrong_clock_submodule parallel release)
add_cdc_pairs(Receivers leaf_duet_control leaf_duet_probe shared_pad_probe)
add_cdc_pairs(Ports logic_alias conditional early_tap leaf_tap bus4 bus_asc bus_shift bus_drop bus_logic)
add_test(NAME conn_sgdc_diff
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_sgdc_diff.py $<TARGET_FILE:svlens>)
add_test(NAME conn_sgdc_paths
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_sgdc.py $<TARGET_FILE:svlens>)
add_test(NAME conn_width_pairs
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_width_pairs.py $<TARGET_FILE:svlens>)
add_test(NAME conn_driver_pairs
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_drivers.py $<TARGET_FILE:svlens>)
add_test(NAME network_json_export
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_network_export.py $<TARGET_FILE:svlens>)
add_test(NAME conn_array_ports
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_arrays.py $<TARGET_FILE:svlens>)
add_test(NAME conn_partial_inputs
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_partial_inputs.py $<TARGET_FILE:svlens>)
add_test(NAME conn_origins
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_origins.py $<TARGET_FILE:svlens>)
add_test(NAME conn_unread_inputs
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_unread_inputs.py $<TARGET_FILE:svlens>)
add_test(NAME conn_unread
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_unread.py $<TARGET_FILE:svlens>)
add_test(NAME conn_port_pairs
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_port_pairs.py $<TARGET_FILE:svlens>)

add_test(NAME cdc_pair_opentitan_spi
    COMMAND python3 -B ${CMAKE_SOURCE_DIR}/bench/opentitan/cdc_audit/test_spi_paths.py $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(cdc_pair_opentitan_spi PROPERTIES SKIP_RETURN_CODE 77 LABELS "opentitan" TIMEOUT 960)

add_test(NAME cdc_structural
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_structural.py $<TARGET_FILE:svlens>)
add_test(NAME cdc_gates
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_gates.py $<TARGET_FILE:svlens>)
add_test(NAME conn_cli_contract
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_cli.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: cdc ---
# Usage-review regressions: Catch2 unit cases plus CLI exit-code/IO checks.
target_sources(svlens-tests PRIVATE test_cdc_usage_parsers.cpp test_cdc_usage_analysis.cpp test_cdc_usage_reports.cpp)
add_test(NAME cdc_cli_usage
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_cli_usage.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-cli ---
# Baseline parser/diff and metrics option parsing. Built from the two
# sources it needs so it stays light next to svlens-tests.
add_executable(svlens-metrics-unit-tests
    test_metrics_baseline_diff.cpp
    ${CMAKE_SOURCE_DIR}/src/metrics/BaselineDiff.cpp
    ${CMAKE_SOURCE_DIR}/src/CommonCli.cpp)
target_include_directories(svlens-metrics-unit-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(svlens-metrics-unit-tests PRIVATE SVLENS_VERSION="${PROJECT_VERSION}")
target_link_libraries(svlens-metrics-unit-tests PRIVATE ${FMT_TARGET} Catch2::Catch2WithMain)
catch_discover_tests(svlens-metrics-unit-tests)

add_test(NAME metrics_baseline
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_baseline.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: integrations ---
# VS Code extension tests use node:test (Node 18+) and a fake vscode module;
# they are registered only when a suitable node is available.
find_program(SVLENS_NODE_EXECUTABLE node)
if(SVLENS_NODE_EXECUTABLE)
    execute_process(COMMAND ${SVLENS_NODE_EXECUTABLE} --version
                    OUTPUT_VARIABLE _svlens_node_version
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    string(REGEX REPLACE "^v([0-9]+).*$" "\\1" _svlens_node_major "${_svlens_node_version}")
    if(_svlens_node_major MATCHES "^[0-9]+$" AND _svlens_node_major GREATER_EQUAL 18)
        add_test(NAME vscode_extension
            COMMAND ${SVLENS_NODE_EXECUTABLE} --test vscode/test/report.test.js
                    vscode/test/extension.test.js
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endif()
endif()

# --- lane: packaging ---
# Installs the build tree and runs scripts/package-release.sh; RUN_SERIAL
# because install_smoke reconfigures the same build dir via `make install`.
add_test(NAME packaging
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_packaging.sh
            $<TARGET_FILE:svlens>
            ${CMAKE_BINARY_DIR}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(packaging PROPERTIES RUN_SERIAL TRUE)

# --- lane: all-mode ---
# test_common_cli.cpp checks the all-mode router against the real metrics
# parser, whose header-only help needs the version string.
target_compile_definitions(svlens-tests PRIVATE SVLENS_VERSION="${PROJECT_VERSION}")
add_test(NAME all_mode
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_all_mode.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-extractor ---
# Exact-number cone extraction checks (hierarchical roots, inline always_ff,
# port links, loops, muxes, depth, normalization, unsupported reporting).
add_test(NAME metrics_extraction
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_extraction.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: cdc-sync ---
# Flop-chain SVA ids against sync_stages on the SVA fixtures; the Verilator
# simulation in the same script stays optional (make test-sva-sim).
add_test(NAME cdc_sva_labels
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_sva_sim.py --labels-only
            --svlens $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: wording-final ---
# One wording per command-line error (repeated option, missing or empty
# value, unknown option, unusable input file, -o naming a file, missing --top)
# in conn, cdc, metrics and all: exit 255, one error line, nothing written.
add_test(NAME cli_wording
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cli_wording.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-fn ---
# Design-wide function-inlining budget: 64 calls of an exponential function
# stay under 1 GiB peak RSS (about 600 MB, 15 s), and 64 CRC calls stay
# exact.
add_test(NAME metrics_inline_budget
    COMMAND ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_inline_budget.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
if(_svlens_all_cxx_flags MATCHES "fsanitize=address")
    set_tests_properties(metrics_inline_budget PROPERTIES ENVIRONMENT SVLENS_TEST_ASAN=1)
endif()
