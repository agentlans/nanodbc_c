/**
 * @file nanodbc_c.h
 * @brief C11 interface to the nanodbc C++ ODBC library.
 *
 * Conventions used throughout this API:
 *
 * - **Status codes.** Every fallible function returns an ::nODBC_Status. `NODBC_OK`
 *   (and `NODBC_NO_DATA` where documented) mean success; negative values are errors.
 *   A human-readable message for the most recent error is available from
 *   nODBC_last_error().
 *
 * - **Handles.** All handles are opaque. Results, statements and transactions keep
 *   their parent connection alive internally, so they may be freed in any order;
 *   the underlying ODBC connection is closed once the connection handle *and* every
 *   handle created from it have been released. Every `*_free` function and
 *   nODBC_disconnect() accept NULL.
 *
 * - **Output parameters.** Out-pointers are reset (to 0 / NULL / false) on entry,
 *   so they hold well-defined values even on failure.
 *
 * - **Text.** All strings are UTF-8 and NUL-terminated.
 *
 * - **String buffers.** Functions that copy text into a caller buffer take
 *   `buf`/`buf_len` and an optional `out_len`. `*out_len` receives the full length
 *   of the value in bytes, excluding the terminator. If the value does not fit,
 *   the call stores as much as fits (never splitting a UTF-8 sequence), always
 *   NUL-terminates when `buf_len > 0`, and returns ::NODBC_ERR_TRUNCATED; retry
 *   with a buffer of `*out_len + 1` bytes. Passing `buf = NULL, buf_len = 0` is a
 *   valid way to query the length.
 *
 * - **NULL values.** Column getters report SQL NULL through the optional
 *   `out_is_null`. When the column is NULL the output is set to `fallback` if
 *   `has_fallback` is true, and to zero / an empty string otherwise.
 *
 * - **Indices.** Column and parameter indices are zero-based.
 *
 * - **Threads.** A connection and the handles derived from it must not be used
 *   from more than one thread at a time. Separate connections may be used
 *   concurrently.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NANODBC_C_VERSION_MAJOR 1
#define NANODBC_C_VERSION_MINOR 0
#define NANODBC_C_VERSION_PATCH 0

#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(NANODBC_C_SHARED)
#    if defined(NANODBC_C_BUILDING)
#      define NANODBC_C_API __declspec(dllexport)
#    else
#      define NANODBC_C_API __declspec(dllimport)
#    endif
#  else
#    define NANODBC_C_API
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  if defined(NANODBC_C_SHARED) && defined(NANODBC_C_BUILDING)
#    define NANODBC_C_API __attribute__((visibility("default")))
#  else
#    define NANODBC_C_API
#  endif
#else
#  define NANODBC_C_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Result codes returned by the API. */
typedef enum nODBC_Status {
    NODBC_OK = 0,              /**< Success. */
    NODBC_NO_DATA = 1,         /**< Success; no more rows (nODBC_res_next()). */
    NODBC_ERR_INVALID_ARG = -1,/**< Bad argument: NULL handle, negative index, unknown column name,
                                    incompatible column type, misuse of a finished transaction, ... */
    NODBC_ERR_DB = -2,         /**< The driver or database reported an error. */
    NODBC_ERR_TRUNCATED = -3,  /**< Output buffer too small; see "String buffers" above. */
    NODBC_ERR_INTERNAL = -4    /**< Out of memory or unexpected internal failure. */
} nODBC_Status;

typedef struct nODBC_Date {
    int32_t year;
    int32_t month;
    int32_t day;
} nODBC_Date;

typedef struct nODBC_Timestamp {
    int32_t year;
    int32_t month;
    int32_t day;
    int32_t hour;
    int32_t minute;
    int32_t second;
    int32_t fractional; /**< Fractional seconds as reported by the driver (ODBC: nanoseconds). */
} nODBC_Timestamp;

typedef struct nODBC_Conn nODBC_Conn;     /**< A database connection. */
typedef struct nODBC_Result nODBC_Result; /**< A result set (forward-only cursor). */
typedef struct nODBC_Stmt nODBC_Stmt;     /**< A prepared statement with bound parameters. */
typedef struct nODBC_Tx nODBC_Tx;         /**< An open transaction. */

/* ------------------------------------------------------------------------- */
/* Errors                                                                    */
/* ------------------------------------------------------------------------- */

/**
 * Returns the most recent error message.
 *
 * With a connection, returns the last error recorded on that connection (or on a
 * statement, result or transaction created from it). With NULL, returns the last
 * error raised on the calling thread, which is the only way to see why
 * nODBC_connect() failed.
 *
 * Messages are not cleared by successful calls. The returned pointer is never NULL
 * and remains valid until the next failing call on the same connection / thread.
 */
NANODBC_C_API const char* nODBC_last_error(const nODBC_Conn* conn);

/** Returns a static, human-readable name for a status code (e.g. "NODBC_ERR_DB"). */
NANODBC_C_API const char* nODBC_status_str(nODBC_Status status);

/* ------------------------------------------------------------------------- */
/* Connections                                                               */
/* ------------------------------------------------------------------------- */

/**
 * Opens a connection using an ODBC connection string,
 * e.g. `"Driver=SQLite3;Database=/tmp/app.db;"`.
 *
 * @param has_timeout  If true, `timeout_sec` is used as the login timeout.
 * @param out_conn     Receives the new connection; release with nODBC_disconnect().
 */
NANODBC_C_API nODBC_Status nODBC_connect(
    const char* conn_str,
    bool has_timeout,
    long timeout_sec,
    nODBC_Conn** out_conn);

/** Opens a connection to a configured DSN. `user` and `pass` may be NULL. */
NANODBC_C_API nODBC_Status nODBC_connect_dsn(
    const char* dsn,
    const char* user,
    const char* pass,
    bool has_timeout,
    long timeout_sec,
    nODBC_Conn** out_conn);

/**
 * Releases a connection handle. The handle must not be used afterwards.
 *
 * The ODBC connection itself is closed once every result, statement and
 * transaction created from it has also been freed. An open transaction that was
 * never committed is rolled back when its handle is freed. Accepts NULL.
 */
NANODBC_C_API nODBC_Status nODBC_disconnect(nODBC_Conn* conn);

/** Copies the ODBC driver name into `buf`. See "String buffers". */
NANODBC_C_API nODBC_Status nODBC_driver_name(
    nODBC_Conn* conn,
    char* buf,
    size_t buf_len,
    size_t* out_len);

/**
 * Executes a SQL statement directly.
 *
 * If the statement produces a result set and `out_res` is non-NULL, `*out_res`
 * receives it (free with nODBC_res_free()). Statements without a result set
 * (DDL, INSERT, UPDATE, ...) leave `*out_res` NULL. `out_res` may be NULL if the
 * caller is not interested in results.
 */
NANODBC_C_API nODBC_Status nODBC_exec(
    nODBC_Conn* conn,
    const char* sql,
    nODBC_Result** out_res);

/* ------------------------------------------------------------------------- */
/* Result sets                                                               */
/* ------------------------------------------------------------------------- */

/**
 * Advances to the next row. Must be called once before reading the first row.
 * Returns NODBC_OK with `*out_has_row = true` on a row, and NODBC_NO_DATA with
 * `*out_has_row = false` at the end.
 */
NANODBC_C_API nODBC_Status nODBC_res_next(nODBC_Result* res, bool* out_has_row);
NANODBC_C_API nODBC_Status nODBC_res_columns(const nODBC_Result* res, short* out_cols);
NANODBC_C_API nODBC_Status nODBC_res_affected_rows(const nODBC_Result* res, long* out_rows);
NANODBC_C_API nODBC_Status nODBC_res_rowset_size(const nODBC_Result* res, unsigned long* out_size);

/** Copies the name of column `col` into `buf`. See "String buffers". */
NANODBC_C_API nODBC_Status nODBC_res_column_name(
    nODBC_Result* res,
    short col,
    char* buf,
    size_t buf_len,
    size_t* out_len);

/** Frees a result set. Accepts NULL. */
NANODBC_C_API void nODBC_res_free(nODBC_Result* res);

/* ------------------------------------------------------------------------- */
/* Column getters                                                            */
/*                                                                           */
/* `_idx` variants take a zero-based column index, `_name` variants a column */
/* name (resolved once per result set and cached). See "NULL values".        */
/* ------------------------------------------------------------------------- */

NANODBC_C_API nODBC_Status nODBC_get_int_idx(
    nODBC_Result* res, short col,
    bool has_fallback, int32_t fallback,
    int32_t* out_val, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_int_name(
    nODBC_Result* res, const char* name,
    bool has_fallback, int32_t fallback,
    int32_t* out_val, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_i64_idx(
    nODBC_Result* res, short col,
    bool has_fallback, int64_t fallback,
    int64_t* out_val, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_i64_name(
    nODBC_Result* res, const char* name,
    bool has_fallback, int64_t fallback,
    int64_t* out_val, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_double_idx(
    nODBC_Result* res, short col,
    bool has_fallback, double fallback,
    double* out_val, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_double_name(
    nODBC_Result* res, const char* name,
    bool has_fallback, double fallback,
    double* out_val, bool* out_is_null);

/**
 * Copies a column value as UTF-8 text into `buf`. See "String buffers".
 *
 * Re-reading the same cell (e.g. to retry after NODBC_ERR_TRUNCATED) is served
 * from an internal cache and does not query the driver again, so the retry
 * pattern is safe even for long columns that ODBC can only read once.
 * A NULL `fallback` with `has_fallback = true` is treated as "".
 */
NANODBC_C_API nODBC_Status nODBC_get_str_idx(
    nODBC_Result* res, short col,
    bool has_fallback, const char* fallback,
    char* buf, size_t buf_len, size_t* out_len,
    bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_str_name(
    nODBC_Result* res, const char* name,
    bool has_fallback, const char* fallback,
    char* buf, size_t buf_len, size_t* out_len,
    bool* out_is_null);

/** Reads a DATE column. A NULL value yields an all-zero date. */
NANODBC_C_API nODBC_Status nODBC_get_date_idx(
    nODBC_Result* res, short col,
    nODBC_Date* out_date, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_date_name(
    nODBC_Result* res, const char* name,
    nODBC_Date* out_date, bool* out_is_null);

/** Reads a TIMESTAMP column. A NULL value yields an all-zero timestamp. */
NANODBC_C_API nODBC_Status nODBC_get_timestamp_idx(
    nODBC_Result* res, short col,
    nODBC_Timestamp* out_ts, bool* out_is_null);

NANODBC_C_API nODBC_Status nODBC_get_timestamp_name(
    nODBC_Result* res, const char* name,
    nODBC_Timestamp* out_ts, bool* out_is_null);

/* ------------------------------------------------------------------------- */
/* Prepared statements                                                       */
/* ------------------------------------------------------------------------- */

/** Creates a statement on `conn`. Free with nODBC_stmt_free(). */
NANODBC_C_API nODBC_Status nODBC_stmt_new(nODBC_Conn* conn, nODBC_Stmt** out_stmt);

/** Prepares `sql` (with `?` placeholders). Discards any previous bindings. */
NANODBC_C_API nODBC_Status nODBC_stmt_prepare(nODBC_Stmt* stmt, const char* sql);

/** Frees a statement. Accepts NULL. */
NANODBC_C_API void nODBC_stmt_free(nODBC_Stmt* stmt);

/*
 * Parameter binding.
 *
 * All bind functions copy their input, so caller memory may be reused or freed
 * as soon as the call returns. Bindings persist across executions until they are
 * replaced by another bind on the same index or the statement is re-prepared.
 */

NANODBC_C_API nODBC_Status nODBC_bind_int(nODBC_Stmt* stmt, short param_idx, int32_t val);
NANODBC_C_API nODBC_Status nODBC_bind_i64(nODBC_Stmt* stmt, short param_idx, int64_t val);
NANODBC_C_API nODBC_Status nODBC_bind_double(nODBC_Stmt* stmt, short param_idx, double val);
NANODBC_C_API nODBC_Status nODBC_bind_str(nODBC_Stmt* stmt, short param_idx, const char* val);

/** Binds SQL NULL to `count` rows of parameter `param_idx`. */
NANODBC_C_API nODBC_Status nODBC_bind_null(nODBC_Stmt* stmt, short param_idx, size_t count);

/*
 * Batch binding for executing a statement over `count` rows at once
 * (pass the same count to nODBC_stmt_exec()).
 *
 * NULLs may be marked either with `null_flags` (true = NULL, `count` entries) or
 * with `null_sentinel` (rows equal to `*null_sentinel` become NULL). Both are
 * optional; if both are given, `null_flags` takes precedence.
 */

NANODBC_C_API nODBC_Status nODBC_bind_int_batch(
    nODBC_Stmt* stmt, short param_idx,
    const int32_t* values, size_t count,
    const bool* null_flags, const int32_t* null_sentinel);

NANODBC_C_API nODBC_Status nODBC_bind_i64_batch(
    nODBC_Stmt* stmt, short param_idx,
    const int64_t* values, size_t count,
    const bool* null_flags, const int64_t* null_sentinel);

NANODBC_C_API nODBC_Status nODBC_bind_float_batch(
    nODBC_Stmt* stmt, short param_idx,
    const float* values, size_t count,
    const bool* null_flags);

NANODBC_C_API nODBC_Status nODBC_bind_double_batch(
    nODBC_Stmt* stmt, short param_idx,
    const double* values, size_t count,
    const bool* null_flags, const double* null_sentinel);

/**
 * Batch-binds `count` strings stored as fixed-width rows, e.g. `char rows[N][M]`
 * with `row_stride_bytes = M`. Each row is read up to its first NUL or
 * `row_stride_bytes` bytes, whichever comes first. A row is bound as NULL if its
 * `null_flags` entry is true, or if its text equals `null_sentinel`.
 */
NANODBC_C_API nODBC_Status nODBC_bind_str_rows(
    nODBC_Stmt* stmt, short param_idx,
    const void* rows_base, size_t count, size_t row_stride_bytes,
    const bool* null_flags, const char* null_sentinel);

/**
 * Executes the prepared statement `exec_count` times (the batch size; use 1 for a
 * single execution). Result-set handling is the same as for nODBC_exec().
 */
NANODBC_C_API nODBC_Status nODBC_stmt_exec(
    nODBC_Stmt* stmt,
    size_t exec_count,
    nODBC_Result** out_res);

/** Executes a batch of `elements` rows inside its own transaction (all or nothing). */
NANODBC_C_API nODBC_Status nODBC_stmt_transact(nODBC_Stmt* stmt, size_t elements);

/* ------------------------------------------------------------------------- */
/* Transactions                                                              */
/* ------------------------------------------------------------------------- */

/** Starts a transaction (disables auto-commit until it ends). */
NANODBC_C_API nODBC_Status nODBC_tx_begin(nODBC_Conn* conn, nODBC_Tx** out_tx);

/** Commits. Fails with NODBC_ERR_INVALID_ARG if already committed or rolled back. */
NANODBC_C_API nODBC_Status nODBC_tx_commit(nODBC_Tx* tx);

/** Rolls back. Fails with NODBC_ERR_INVALID_ARG if already committed or rolled back. */
NANODBC_C_API nODBC_Status nODBC_tx_rollback(nODBC_Tx* tx);

/** Frees a transaction, rolling it back if it was neither committed nor rolled back. */
NANODBC_C_API void nODBC_tx_free(nODBC_Tx* tx);

#ifdef __cplusplus
}
#endif
