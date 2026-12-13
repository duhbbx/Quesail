#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QUESAIL_PRO_ABI_VERSION 1u

#if defined(_WIN32) || defined(__CYGWIN__)
#  ifdef QUESAIL_PRO_BUILDING_DLL
#    define QUESAIL_PRO_EXPORT __declspec(dllexport)
#  else
#    define QUESAIL_PRO_EXPORT __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  ifdef QUESAIL_PRO_BUILDING_DLL
#    define QUESAIL_PRO_EXPORT __attribute__((visibility("default")))
#  else
#    define QUESAIL_PRO_EXPORT
#  endif
#else
#  define QUESAIL_PRO_EXPORT
#endif

typedef enum QuesailProStatus {
    QS_PRO_OK = 0,
    QS_PRO_ERR_INVALID_ARG = 1001,
    QS_PRO_ERR_INTERNAL = 1002,
    QS_PRO_ERR_NOT_LOADED = 1003,
    QS_PRO_ERR_HOST_DENIED = 2001,
    QS_PRO_ERR_SESSION_INVALID = 2002,
    QS_PRO_ERR_LICENSE_REQUIRED = 4000,
    QS_PRO_ERR_LICENSE_TABLE_LIMIT = 4001,
    QS_PRO_ERR_LICENSE_DATA_LIMIT = 4002,
    QS_PRO_ERR_LICENSE_EXPIRED = 4003,
    QS_PRO_ERR_LICENSE_MACHINE_MISMATCH = 4004,
    QS_PRO_ERR_LICENSE_INVALID_SIGNATURE = 4005,
    QS_PRO_ERR_LICENSE_SEAT_LIMIT = 4006
} QuesailProStatus;

typedef struct QuesailProSession QuesailProSession;

/* ============================================================================
 * 1. Document Export Dynamic Library (PDF / Word .docx + >100p Watermark)
 * ============================================================================ */
typedef struct QuesailDocExportApiV1 {
    uint32_t abi_version;
    void (*free_string)(char *s);
    QuesailProStatus (*export_pdf)(QuesailProSession *session,
                                   const char *storage_dir,
                                   const char *html_utf8,
                                   const char *title_utf8,
                                   const char *out_path_utf8,
                                   int32_t max_free_pages,
                                   const char *watermark_text_utf8,
                                   int32_t *out_page_count,
                                   int32_t *out_watermarked,
                                   char **out_err);
    QuesailProStatus (*export_docx)(QuesailProSession *session,
                                    const char *storage_dir,
                                    const char *html_utf8,
                                    const char *title_utf8,
                                    const char *out_path_utf8,
                                    int32_t max_free_pages,
                                    const char *watermark_text_utf8,
                                    int32_t *out_page_count,
                                    int32_t *out_watermarked,
                                    char **out_err);
} QuesailDocExportApiV1;

typedef QuesailProStatus (*QuesailDocExportBootstrapFn)(uint32_t requested_abi,
                                                        const char *host_context_json,
                                                        QuesailProSession **out_session,
                                                        const QuesailDocExportApiV1 **out_api);

/* ============================================================================
 * 2. SQL Engine Dynamic Library (Zero-Qt Parser / Semantic / Completion / IR)
 * ============================================================================ */
typedef struct QuesailSqlEngineApiV1 {
    uint32_t abi_version;
    void (*free_string)(char *s);
    QuesailProStatus (*diagnose_json)(QuesailProSession *session,
                                      const char *dialect_key,
                                      const char *sql_utf8,
                                      char **out_json);
    QuesailProStatus (*complete_json)(QuesailProSession *session,
                                      const char *dialect_key,
                                      const char *sql_utf8,
                                      int32_t cursor_offset,
                                      char **out_json);
    QuesailProStatus (*outline_json)(QuesailProSession *session,
                                     const char *dialect_key,
                                     const char *sql_utf8,
                                     char **out_json);
    QuesailProStatus (*format_sql)(QuesailProSession *session,
                                   const char *dialect_key,
                                   const char *sql_utf8,
                                   char **out_sql);
    QuesailProStatus (*convert_sql_json)(QuesailProSession *session,
                                         const char *source_dialect_key,
                                         const char *target_dialect_key,
                                         const char *sql_utf8,
                                         char **out_json);
} QuesailSqlEngineApiV1;

typedef QuesailProStatus (*QuesailSqlEngineBootstrapFn)(uint32_t requested_abi,
                                                        const char *host_context_json,
                                                        QuesailProSession **out_session,
                                                        const QuesailSqlEngineApiV1 **out_api);

/* ============================================================================
 * 3. Migration & Collaboration Pro Library (License + Metering + Collab Gate)
 * ============================================================================ */
typedef struct QuesailMigrationProApiV1 {
    uint32_t abi_version;
    void (*free_string)(char *s);

    /* License & offline/online activation */
    QuesailProStatus (*license_machine_request)(QuesailProSession *session,
                                                char **out_request_code);
    QuesailProStatus (*license_activate)(QuesailProSession *session,
                                         const char *storage_dir,
                                         const char *token_or_path_utf8,
                                         char **out_status_json,
                                         char **out_err);
    QuesailProStatus (*license_deactivate)(QuesailProSession *session,
                                           const char *storage_dir,
                                           char **out_receipt_code,
                                           char **out_err);
    QuesailProStatus (*license_status_json)(QuesailProSession *session,
                                            const char *storage_dir,
                                            char **out_status_json);

    /* Cross-database migration limits & live S5 byte meter */
    QuesailProStatus (*migration_check_plan_limits)(QuesailProSession *session,
                                                    const char *storage_dir,
                                                    int64_t table_count,
                                                    int64_t estimated_bytes,
                                                    char **out_err);
    QuesailProStatus (*migration_meter_begin)(QuesailProSession *session,
                                              const char *storage_dir,
                                              int64_t table_count,
                                              uint64_t *out_meter_id,
                                              char **out_err);
    QuesailProStatus (*migration_meter_record_bytes)(QuesailProSession *session,
                                                     const char *storage_dir,
                                                     uint64_t meter_id,
                                                     int64_t delta_bytes,
                                                     char **out_err);
    QuesailProStatus (*migration_meter_end)(QuesailProSession *session,
                                            uint64_t meter_id);

    /* Collaboration entitlement gate */
    QuesailProStatus (*collab_check_access)(QuesailProSession *session,
                                            const char *storage_dir,
                                            char **out_err);

    /* Non-mutating license inspection (validates signature, metadata & machine match) */
    QuesailProStatus (*license_inspect)(QuesailProSession *session,
                                        const char *storage_dir,
                                        const char *token_or_path_utf8,
                                        char **out_status_json,
                                        char **out_err);
} QuesailMigrationProApiV1;

typedef QuesailProStatus (*QuesailMigrationProBootstrapFn)(uint32_t requested_abi,
                                                           const char *host_context_json,
                                                           QuesailProSession **out_session,
                                                           const QuesailMigrationProApiV1 **out_api);

#ifdef __cplusplus
}
#endif
