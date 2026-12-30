find_package(Threads REQUIRED)
set(_quesail_sql_optimizer_type STATIC)
if(QUESAIL_SHARED_CORE)
    set(_quesail_sql_optimizer_type SHARED)
endif()

function(quesail_configure_sql_lib target_name)
    target_include_directories(${target_name} PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../include"
    )
    set_target_properties(${target_name} PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
        AUTOMOC OFF)
    if(QUESAIL_SHARED_CORE)
        set_target_properties(${target_name} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
        if(APPLE)
            set_target_properties(${target_name} PROPERTIES
                MACOSX_RPATH ON
                INSTALL_NAME_DIR "@rpath"
                INSTALL_RPATH "@loader_path")
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set_target_properties(${target_name} PROPERTIES INSTALL_RPATH "$ORIGIN")
        endif()
    endif()
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic "$<$<OR:$<CONFIG:>,$<CONFIG:Debug>>:-O2>")
    endif()
endfunction()

# Acyclic SQL middle/back-end layers:
#   quesail_sql_syntax -> quesail_sql_sema -> quesail_sql_ir -> { quesail_sql_optimizer, quesail_sql_ide } -> quesail_sql_lint -> quesail_sql_lsp
add_library(quesail_sql_ir ${_quesail_sql_optimizer_type}
    dialect_policy.cpp
    ir_model_helpers.cpp
    rex.cpp
    rex_algebra.cpp
    rex_egraph.cpp
    rex_equivalence.cpp
    rex_lowering.cpp
    rex_semantic.cpp
    rex_ir_helpers.cpp
    rex_model_bridge.cpp
    rex_dialect_render.cpp
    ir_flat_render.cpp
    ir_rel_to_sql.cpp
    ir_rel_to_sql_advanced.cpp
    ir_rel_to_sql_canonical_expr.cpp
    ir_rel_to_sql_canonical_ops.cpp
    procedural_ir.cpp
)
target_link_libraries(quesail_sql_ir PUBLIC quesail_sql_sema)
quesail_configure_sql_lib(quesail_sql_ir)

add_library(quesail_sql_optimizer ${_quesail_sql_optimizer_type}
    optimizer.cpp
    cst_to_rel.cpp
    logical.cpp
    dialect_progressive_ir.cpp
    ir_conversion.cpp
    memo.cpp
    memo_rules.cpp
    memo_rules_join.cpp
    memo_cost.cpp
    cost_model.cpp
    join_order.cpp
    calc.cpp
    advice.cpp
    dump.cpp
    rel_metadata.cpp
    rel_rule.cpp
    rel_rule_extended.cpp
    rel_rule_algebraic.cpp
    hep.cpp
    hep_aggregate.cpp
    hep_join.cpp
    hep_rex_join.cpp
    hep_subquery_unnest.cpp
    hep_union.cpp
    interpreter.cpp
    interpreter_eval.cpp
    interpreter_eval_expr.cpp
    interpreter_functions.cpp
    interpreter_rex.cpp
    local_numeric.cpp
    materialized_view.cpp
    plan_sql.cpp
    plan_compare.cpp
    explain_feedback.cpp
    explain_antipatterns.cpp
    equivalence_verifier.cpp
    conversion_verifier.cpp
    rel_egraph.cpp
    egglog_lattice.cpp
    dag_extractor.cpp
    colored_egraph.cpp
    usemiring_equivalence.cpp
    virtual_index_advisor.cpp
    semantic_query_opt.cpp
    counterexample_generator.cpp
    workload_index_advisor.cpp
    dialect_cost_extractor.cpp
    differential_test_synth.cpp
    migration_safety_prover.cpp
    smt_arithmetic_solver.cpp
)
target_link_libraries(quesail_sql_optimizer PUBLIC quesail_sql_ir)
quesail_configure_sql_lib(quesail_sql_optimizer)

add_library(quesail_sql_lint ${_quesail_sql_optimizer_type}
    lint.cpp
    lint_query_rules.cpp
    lint_cst_rules.cpp
    lint_cst_query_rules.cpp
    lint_custom_rules.cpp
    lint_rule_pack_parser.cpp
    lint_optimizer_fixes.cpp
    lint_semantic_traps.cpp
    lint_doris.cpp
    lint_extended_rules.cpp
    lint_registry.cpp
    procedural_flow.cpp
    procedural_advanced_analysis.cpp
    compilation_cache.cpp
    query_graph.cpp
    query_graph_catalog.cpp
    rewrite_rule_dsl.cpp
    rewrite_rule_packs.cpp
    smart_advisor.cpp
    deep_semantic_lint.cpp
    sql_pattern_dsl.cpp
)
target_link_libraries(quesail_sql_lint PUBLIC quesail_sql_optimizer quesail_sql_ide)
quesail_configure_sql_lib(quesail_sql_lint)

add_library(quesail_sql_lsp ${_quesail_sql_optimizer_type}
    ../lsp/server.cpp
    ../lsp/server_inprocess.cpp
    ../lsp/server_query_graph.cpp
    ../lsp/server_refactoring.cpp
    ../lsp/server_v16_bridge.cpp
)
target_link_libraries(quesail_sql_lsp PUBLIC quesail_sql_lint)
quesail_configure_sql_lib(quesail_sql_lsp)

add_library(quesail_sql_c SHARED
    ../capi/c_api.cpp
    ../capi/c_api_v16.cpp
    ../capi/c_api_v16_wave2.cpp
)
target_link_libraries(quesail_sql_c PRIVATE quesail_sql_lsp)
quesail_configure_sql_lib(quesail_sql_c)
set_target_properties(quesail_sql_c PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    DEFINE_SYMBOL QUESAIL_SQL_C_EXPORTS
    BUILD_RPATH "${CMAKE_BINARY_DIR}"
)
if(APPLE)
    set_target_properties(quesail_sql_c PROPERTIES
        MACOSX_RPATH ON
        INSTALL_NAME_DIR "@rpath"
        INSTALL_RPATH "@loader_path")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_target_properties(quesail_sql_c PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()

if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
 add_executable(quesail-sql-optimizer-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/optimizer_test.cpp")
 target_link_libraries(quesail-sql-optimizer-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-optimizer-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-optimizer COMMAND quesail-sql-optimizer-tests)
 set_tests_properties(quesail-sql-optimizer PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-interpreter-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/interpreter_test.cpp")
 target_link_libraries(quesail-sql-interpreter-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-interpreter-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-interpreter COMMAND quesail-sql-interpreter-tests)
 set_tests_properties(quesail-sql-interpreter PROPERTIES TIMEOUT 30 LABELS "sql;unit")
endif()

if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
 add_executable(quesail-sql-rel-metadata-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/rel_metadata_test.cpp")
 target_link_libraries(quesail-sql-rel-metadata-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-rel-metadata-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-rel-metadata COMMAND quesail-sql-rel-metadata-tests)
 set_tests_properties(quesail-sql-rel-metadata PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-lint-tests
     "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/lint_test.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/lint_extended_rules_test.cpp")
 target_link_libraries(quesail-sql-lint-tests PRIVATE quesail_sql_lint)
 set_target_properties(quesail-sql-lint-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-lint COMMAND quesail-sql-lint-tests)
 set_tests_properties(quesail-sql-lint PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-doris-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/doris_optimizer_conversion_test.cpp")
 target_link_libraries(quesail-sql-doris-tests PRIVATE quesail_sql_lint quesail_sql_optimizer)
 set_target_properties(quesail-sql-doris-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-doris COMMAND quesail-sql-doris-tests)
 set_tests_properties(quesail-sql-doris PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-lsp-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/lsp_test.cpp")
 target_link_libraries(quesail-sql-lsp-tests PRIVATE quesail_sql_lsp)
 set_target_properties(quesail-sql-lsp-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-lsp COMMAND quesail-sql-lsp-tests)
 set_tests_properties(quesail-sql-lsp PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-lsp-inprocess-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/lsp_inprocess_pipeline_test.cpp")
 target_link_libraries(quesail-sql-lsp-inprocess-tests PRIVATE quesail_sql_lsp)
 set_target_properties(quesail-sql-lsp-inprocess-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-lsp-inprocess COMMAND quesail-sql-lsp-inprocess-tests)
 set_tests_properties(quesail-sql-lsp-inprocess PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-rex-ir-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/rex_ir_test.cpp")
 target_link_libraries(quesail-sql-rex-ir-tests PRIVATE quesail_sql_lint)
 set_target_properties(quesail-sql-rex-ir-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-rex-ir COMMAND quesail-sql-rex-ir-tests)
 set_tests_properties(quesail-sql-rex-ir PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-arch-v2-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/arch_v2_test.cpp")
 target_link_libraries(quesail-sql-arch-v2-tests PRIVATE quesail_sql_lsp)
 set_target_properties(quesail-sql-arch-v2-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-arch-v2 COMMAND quesail-sql-arch-v2-tests)
 set_tests_properties(quesail-sql-arch-v2 PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-explain-feedback-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/explain_feedback_test.cpp")
 target_link_libraries(quesail-sql-explain-feedback-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-explain-feedback-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
 add_test(NAME quesail-sql-explain-feedback COMMAND quesail-sql-explain-feedback-tests)
 set_tests_properties(quesail-sql-explain-feedback PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-dialect-plugin-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_plugin_test.cpp")
 target_link_libraries(quesail-sql-dialect-plugin-tests PRIVATE quesail_sql_ir Threads::Threads)
 set_target_properties(quesail-sql-dialect-plugin-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-dialect-plugin COMMAND quesail-sql-dialect-plugin-tests)
 set_tests_properties(quesail-sql-dialect-plugin PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-c-api-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/c_api_test.cpp")
 target_link_libraries(quesail-sql-c-api-tests PRIVATE quesail_sql_c quesail_sql_lint)
 set_target_properties(quesail-sql-c-api-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-c-api COMMAND quesail-sql-c-api-tests)
 set_tests_properties(quesail-sql-c-api PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-optimizer-pure-rex-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/optimizer_pure_rex_test.cpp")
 target_link_libraries(quesail-sql-optimizer-pure-rex-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-optimizer-pure-rex-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-optimizer-pure-rex COMMAND quesail-sql-optimizer-pure-rex-tests)
 set_tests_properties(quesail-sql-optimizer-pure-rex PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-ir-rel-to-sql-convergence-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/ir_rel_to_sql_convergence_test.cpp")
 target_link_libraries(quesail-sql-ir-rel-to-sql-convergence-tests PRIVATE quesail_sql_optimizer)
 set_target_properties(quesail-sql-ir-rel-to-sql-convergence-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-ir-rel-to-sql-convergence COMMAND quesail-sql-ir-rel-to-sql-convergence-tests)
 set_tests_properties(quesail-sql-ir-rel-to-sql-convergence PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-refactoring-query-rename-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/refactoring_query_and_rename_test.cpp")
 target_link_libraries(quesail-sql-refactoring-query-rename-tests PRIVATE quesail_sql_lsp Threads::Threads)
 set_target_properties(quesail-sql-refactoring-query-rename-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-refactoring-query-rename COMMAND quesail-sql-refactoring-query-rename-tests)
 set_tests_properties(quesail-sql-refactoring-query-rename PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-query-graph-v2 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/query_graph_v2_test.cpp")
 target_link_libraries(quesail-sql-query-graph-v2 PRIVATE quesail_sql_lsp Threads::Threads)
 set_target_properties(quesail-sql-query-graph-v2 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-query-graph-v2 COMMAND quesail-sql-query-graph-v2)
 set_tests_properties(quesail-sql-query-graph-v2 PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-procedural-ir-cost "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/procedural_ir_and_cost_model_test.cpp")
 target_link_libraries(quesail-sql-procedural-ir-cost PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-procedural-ir-cost PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-procedural-ir-cost COMMAND quesail-sql-procedural-ir-cost)
 set_tests_properties(quesail-sql-procedural-ir-cost PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-dialect-manifest-rewrite "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_manifest_and_rewrite_dsl_test.cpp")
 target_link_libraries(quesail-sql-dialect-manifest-rewrite PRIVATE quesail_sql_c quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-dialect-manifest-rewrite PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-dialect-manifest-rewrite COMMAND quesail-sql-dialect-manifest-rewrite)
 set_tests_properties(quesail-sql-dialect-manifest-rewrite PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-formatter-corpus-80 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/formatter_corpus_80_test.cpp")
 target_link_libraries(quesail-sql-formatter-corpus-80 PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-formatter-corpus-80 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-formatter-corpus-80 COMMAND quesail-sql-formatter-corpus-80)
 set_tests_properties(quesail-sql-formatter-corpus-80 PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-equivalence-verifier "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/equivalence_verifier_test.cpp")
 target_link_libraries(quesail-sql-equivalence-verifier PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-equivalence-verifier PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-equivalence-verifier COMMAND quesail-sql-equivalence-verifier)
 set_tests_properties(quesail-sql-equivalence-verifier PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-rewrite-dsl-typed "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/rewrite_rule_dsl_typed_test.cpp")
 target_link_libraries(quesail-sql-rewrite-dsl-typed PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-rewrite-dsl-typed PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-rewrite-dsl-typed COMMAND quesail-sql-rewrite-dsl-typed)
 set_tests_properties(quesail-sql-rewrite-dsl-typed PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-rex-egraph-advisor "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/rex_egraph_and_index_advisor_test.cpp")
 target_link_libraries(quesail-sql-rex-egraph-advisor PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-rex-egraph-advisor PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-rex-egraph-advisor COMMAND quesail-sql-rex-egraph-advisor)
 set_tests_properties(quesail-sql-rex-egraph-advisor PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-procedural-region-ssa-taint "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/procedural_region_ssa_taint_test.cpp")
 target_link_libraries(quesail-sql-procedural-region-ssa-taint PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-procedural-region-ssa-taint PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-procedural-region-ssa-taint COMMAND quesail-sql-procedural-region-ssa-taint)
 set_tests_properties(quesail-sql-procedural-region-ssa-taint PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-perf-regression-bench "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/perf_regression_bench_test.cpp")
 target_link_libraries(quesail-sql-perf-regression-bench PRIVATE quesail_sql_lsp quesail_sql_syntax Threads::Threads)
 set_target_properties(quesail-sql-perf-regression-bench PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-perf-regression-bench COMMAND quesail-sql-perf-regression-bench)
 set_tests_properties(quesail-sql-perf-regression-bench PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-cst-event-zero-copy-ast "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/cst_event_zero_copy_ast_test.cpp")
 target_link_libraries(quesail-sql-cst-event-zero-copy-ast PRIVATE quesail_sql_lsp quesail_sql_syntax Threads::Threads)
 set_target_properties(quesail-sql-cst-event-zero-copy-ast PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-cst-event-zero-copy-ast COMMAND quesail-sql-cst-event-zero-copy-ast)
 set_tests_properties(quesail-sql-cst-event-zero-copy-ast PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-cst-to-rel
     "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/cst_to_rel_lowering_test.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/ir_header_isolation_check.cpp")
 target_link_libraries(quesail-sql-cst-to-rel PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-cst-to-rel PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-cst-to-rel COMMAND quesail-sql-cst-to-rel)
 set_tests_properties(quesail-sql-cst-to-rel PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-cst-lint "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/cst_lint_rules_test.cpp")
 target_link_libraries(quesail-sql-cst-lint PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-cst-lint PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-cst-lint COMMAND quesail-sql-cst-lint)
 set_tests_properties(quesail-sql-cst-lint PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-rel-egraph-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/rel_egraph_usemiring_test.cpp")
 target_link_libraries(quesail-sql-rel-egraph-tests PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-rel-egraph-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-rel-egraph COMMAND quesail-sql-rel-egraph-tests)
 set_tests_properties(quesail-sql-rel-egraph PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-salsa-graph-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/salsa_query_graph_test.cpp")
 target_link_libraries(quesail-sql-salsa-graph-tests PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-salsa-graph-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-salsa-graph COMMAND quesail-sql-salsa-graph-tests)
 set_tests_properties(quesail-sql-salsa-graph PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-smart-advisor-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/smart_advisor_test.cpp")
 target_link_libraries(quesail-sql-smart-advisor-tests PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-smart-advisor-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-smart-advisor COMMAND quesail-sql-smart-advisor-tests)
 set_tests_properties(quesail-sql-smart-advisor PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-utilities-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_utilities_test.cpp")
 target_include_directories(quesail-sql-utilities-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
 target_link_libraries(quesail-sql-utilities-tests PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-utilities-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-utilities COMMAND quesail-sql-utilities-tests)
 set_tests_properties(quesail-sql-utilities PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-egglog-colored-dag-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/egglog_colored_dag_test.cpp")
 target_link_libraries(quesail-sql-egglog-colored-dag-tests PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-egglog-colored-dag-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-egglog-colored-dag COMMAND quesail-sql-egglog-colored-dag-tests)
 set_tests_properties(quesail-sql-egglog-colored-dag PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-refinement-and-bidirectional-type "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/refinement_and_bidirectional_type_test.cpp")
 target_link_libraries(quesail-sql-refinement-and-bidirectional-type PRIVATE quesail_sql_lsp Threads::Threads)
 set_target_properties(quesail-sql-refinement-and-bidirectional-type PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-refinement-and-bidirectional-type COMMAND quesail-sql-refinement-and-bidirectional-type)
 set_tests_properties(quesail-sql-refinement-and-bidirectional-type PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-dialect-progressive-ir-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_progressive_ir_test.cpp")
 target_link_libraries(quesail-sql-dialect-progressive-ir-tests PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-dialect-progressive-ir-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-dialect-progressive-ir COMMAND quesail-sql-dialect-progressive-ir-tests)
 set_tests_properties(quesail-sql-dialect-progressive-ir PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-wave2-opt-counterexample "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_wave2_opt_counterexample_test.cpp")
 target_link_libraries(quesail-sql-v16-wave2-opt-counterexample PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-v16-wave2-opt-counterexample PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-wave2-opt-counterexample COMMAND quesail-sql-v16-wave2-opt-counterexample)
 set_tests_properties(quesail-sql-v16-wave2-opt-counterexample PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-wave2-conversion "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_wave2_conversion_test.cpp")
 target_link_libraries(quesail-sql-v16-wave2-conversion PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-v16-wave2-conversion PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-wave2-conversion COMMAND quesail-sql-v16-wave2-conversion)
 set_tests_properties(quesail-sql-v16-wave2-conversion PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-wave3-lint-dsl "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_wave3_lint_dsl_test.cpp")
 target_link_libraries(quesail-sql-v16-wave3-lint-dsl PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-v16-wave3-lint-dsl PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-wave3-lint-dsl COMMAND quesail-sql-v16-wave3-lint-dsl)
 set_tests_properties(quesail-sql-v16-wave3-lint-dsl PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-lsp-capi-integration "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_lsp_capi_integration_test.cpp")
 target_link_libraries(quesail-sql-v16-lsp-capi-integration PRIVATE quesail_sql_c quesail_sql_lsp Threads::Threads)
 set_target_properties(quesail-sql-v16-lsp-capi-integration PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF BUILD_RPATH "${CMAKE_BINARY_DIR}")
 add_test(NAME quesail-sql-v16-lsp-capi-integration COMMAND quesail-sql-v16-lsp-capi-integration)
 set_tests_properties(quesail-sql-v16-lsp-capi-integration PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-hotpath-integration "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_hotpath_integration_test.cpp")
 target_link_libraries(quesail-sql-v16-hotpath-integration PRIVATE quesail_sql_lint Threads::Threads)
 set_target_properties(quesail-sql-v16-hotpath-integration PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-hotpath-integration COMMAND quesail-sql-v16-hotpath-integration)
 set_tests_properties(quesail-sql-v16-hotpath-integration PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-stage1-convergence "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_stage1_convergence_test.cpp")
 target_link_libraries(quesail-sql-v16-stage1-convergence PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-v16-stage1-convergence PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-stage1-convergence COMMAND quesail-sql-v16-stage1-convergence)
 set_tests_properties(quesail-sql-v16-stage1-convergence PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v16-lsp-stdio "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v16_lsp_stdio_protocol_test.cpp")
 target_link_libraries(quesail-sql-v16-lsp-stdio PRIVATE quesail_sql_lsp Threads::Threads)
 set_target_properties(quesail-sql-v16-lsp-stdio PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v16-lsp-stdio COMMAND quesail-sql-v16-lsp-stdio)
 set_tests_properties(quesail-sql-v16-lsp-stdio PROPERTIES TIMEOUT 30 LABELS "sql;unit")

 add_executable(quesail-sql-v17-track3-4-core "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/v17_track3_4_core_test.cpp")
 target_link_libraries(quesail-sql-v17-track3-4-core PRIVATE quesail_sql_optimizer Threads::Threads)
 set_target_properties(quesail-sql-v17-track3-4-core PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
 add_test(NAME quesail-sql-v17-track3-4-core COMMAND quesail-sql-v17-track3-4-core)
 set_tests_properties(quesail-sql-v17-track3-4-core PROPERTIES TIMEOUT 30 LABELS "sql;unit")
endif()
