// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#ifndef QUESAIL_SQL_C_API_H
#define QUESAIL_SQL_C_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(QUESAIL_SQL_C_EXPORTS)
#    define QUESAIL_SQL_C_API __declspec(dllexport)
#  else
#    define QUESAIL_SQL_C_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define QUESAIL_SQL_C_API __attribute__((visibility("default")))
#else
#  define QUESAIL_SQL_C_API
#endif

#define QUESAIL_SQL_C_ABI_VERSION 1u

/** Returns QUESAIL_SQL_C_ABI_VERSION for runtime compatibility checks. */
QUESAIL_SQL_C_API uint32_t quesail_sql_abi_version(void);

/** Frees any UTF-8 JSON string returned by quesail_sql_* functions. NULL-safe. */
QUESAIL_SQL_C_API void quesail_sql_free(char *ptr);

/**
 * Generic stateless JSON dispatcher.
 * Supported ops: "parse_cst" (aliases: "parse", "parse/cst", "cst"),
 * "lint", "validate_rule_pack" (alias: "validate-rule-pack"),
 * "format", "complete", "convert", "optimize",
 * "explain_feedback" (aliases: "explain-feedback", "explain"),
 * "refactor",
 * "validate_ai_sql", "check_equivalence", "deep_lint",
 * "infer_format_style", "fk_join_suggestions", "dirty_format",
 * "workload_index_plan", "semantic_optimize", "multi_dialect_extract",
 * "procedural_deep_lower", "diff_test_synth", "prove_migration_safety".
 */
QUESAIL_SQL_C_API char *quesail_sql_invoke(const char *op, const char *request_json);

QUESAIL_SQL_C_API char *quesail_sql_parse_cst(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_lint(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_validate_rule_pack(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_format(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_complete(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_convert(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_optimize(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_explain_feedback(const char *request_json);
QUESAIL_SQL_C_API char *quesail_sql_refactor(const char *request_json);

/**
 * Parses and registers a data-driven JSON dialect manifest into DialectRegistry.
 * Returns 0 on success and non-zero on error. Writes a malloc-allocated UTF-8
 * JSON response to *out_json (if non-NULL); caller frees it with quesail_sql_free.
 */
QUESAIL_SQL_C_API int quesail_sql_register_dialect_manifest(const char *manifest_json,
                                                            char **out_json);

/**
 * Parses a declarative rewrite rule pack JSON and applies non-overlapping
 * conflict-free rewrites from source_dialect to target_dialect.
 * Returns 0 on success and non-zero on error. Writes a malloc-allocated UTF-8
 * JSON response to *out_json (if non-NULL); caller frees it with quesail_sql_free.
 */
QUESAIL_SQL_C_API int quesail_sql_apply_rewrite_pack(const char *source_dialect,
                                                     const char *target_dialect,
                                                     const char *sql,
                                                     const char *rule_pack_json,
                                                     char **out_json);

#ifdef __cplusplus
}
#endif

#endif /* QUESAIL_SQL_C_API_H */
