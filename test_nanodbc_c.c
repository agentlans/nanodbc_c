#include "nanodbc_c.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool check_status(nODBC_Status st, const nODBC_Conn* conn, const char* step) {
    if (st == NODBC_OK || st == NODBC_NO_DATA) {
        return true;
    }
    const char* err = nODBC_last_error(conn);
    fprintf(
        stderr,
        "[FAIL] %s: status=%d (%s)\n",
        step,
        (int)st,
        (err && err[0] != '\0') ? err : "no error message");
    return false;
}

static bool exec_sql(nODBC_Conn* conn, const char* sql, nODBC_Result** out_res) {
    nODBC_Status st = nODBC_exec(conn, sql, out_res);
    return check_status(st, conn, sql);
}

static bool show_results(nODBC_Conn* conn, nODBC_Result* results) {
    if (!results) {
        return true;
    }

    short columns = 0;
    long affected_rows = 0;
    unsigned long rowset_size = 0;

    if (!check_status(nODBC_res_columns(results, &columns), conn, "res_columns")) {
        return false;
    }
    if (!check_status(nODBC_res_affected_rows(results, &affected_rows), conn, "res_affected_rows")) {
        return false;
    }
    if (!check_status(nODBC_res_rowset_size(results, &rowset_size), conn, "res_rowset_size")) {
        return false;
    }

    printf(
        "\nDisplaying %ld rows (%lu fetched at a time):\n",
        affected_rows,
        rowset_size);

    printf("row\t");
    for (short i = 0; i < columns; ++i) {
        char col_name[256] = {0};
        size_t col_name_len = 0;
        if (!check_status(
                nODBC_res_column_name(results, i, col_name, sizeof(col_name), &col_name_len),
                conn,
                "res_column_name")) {
            nODBC_res_free(results);
            return false;
        }
        printf("%s\t", col_name);
    }
    printf("\n");

    long rows_displayed = 0;
    for (;;) {
        bool has_row = false;
        nODBC_Status st = nODBC_res_next(results, &has_row);
        if (!check_status(st, conn, "res_next")) {
            nODBC_res_free(results);
            return false;
        }
        if (st == NODBC_NO_DATA || !has_row) {
            break;
        }

        printf("%ld\t", rows_displayed++);
        for (short col = 0; col < columns; ++col) {
            char cell_buf[512] = {0};
            size_t cell_len = 0;
            bool is_null = false;
            nODBC_Status gst = nODBC_get_str_idx(
                results,
                col,
                false,
                NULL,
                cell_buf,
                sizeof(cell_buf),
                &cell_len,
                &is_null);
            if (!check_status(gst, conn, "get_str_idx")) {
                nODBC_res_free(results);
                return false;
            }
            if (is_null) {
                printf("(null)\t");
            } else {
                printf("(%s)\t", cell_buf);
            }
        }
        printf("\n");
    }

    return true;
}

static bool run_extended_types_test(nODBC_Conn* conn) {
    /* Big integers and doubles via prepared bindings */
    if (!exec_sql(conn, "drop table if exists ext_types_test;", NULL)) {
        return false;
    }
    if (!exec_sql(
            conn,
            "create table ext_types_test (big_val bigint, dbl_val double precision, ts_val datetime);",
            NULL)) {
        return false;
    }

    nODBC_Stmt* stmt = NULL;
    if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(ext_types_test)")) {
        return false;
    }
    if (!check_status(
            nODBC_stmt_prepare(
                stmt,
                "insert into ext_types_test (big_val, dbl_val, ts_val) values (?, ?, current_timestamp);"),
            conn,
            "prepare insert ext_types_test")) {
        nODBC_stmt_free(stmt);
        return false;
    }

    const int64_t big_num = 5000000000LL; /* Greater than 32-bit int max */
    const double dbl_num = 3.141592653589793;

    if (!check_status(nODBC_bind_i64(stmt, 0, big_num), conn, "bind_i64(0)")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(nODBC_bind_double(stmt, 1, dbl_num), conn, "bind_double(1)")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(nODBC_stmt_exec(stmt, 1, NULL), conn, "stmt_exec ext_types_test")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    nODBC_stmt_free(stmt);

    /* Retrieve int64_t, double, and full timestamp */
    nODBC_Result* res = NULL;
    if (!exec_sql(
            conn,
            "select big_val, dbl_val, ts_val from ext_types_test;",
            &res)) {
        return false;
    }

    bool has_row = false;
    nODBC_Status st = nODBC_res_next(res, &has_row);
    if (!check_status(st, conn, "ext_types_test res_next")) {
        nODBC_res_free(res);
        return false;
    }

    if (has_row) {
        int64_t out_big = 0;
        double out_dbl = 0.0;
        nODBC_Timestamp out_ts = {0};
        bool null_big = false;
        bool null_dbl = false;
        bool null_ts = false;

        if (!check_status(
                nODBC_get_i64_idx(res, 0, false, 0, &out_big, &null_big),
                conn,
                "get_i64_idx(0)")) {
            nODBC_res_free(res);
            return false;
        }
        if (!check_status(
                nODBC_get_double_idx(res, 1, false, 0.0, &out_dbl, &null_dbl),
                conn,
                "get_double_idx(1)")) {
            nODBC_res_free(res);
            return false;
        }
        if (!check_status(
                nODBC_get_timestamp_idx(res, 2, &out_ts, &null_ts),
                conn,
                "get_timestamp_idx(2)")) {
            nODBC_res_free(res);
            return false;
        }

        printf(
            "\next_types -> big=%lld (null=%d), dbl=%.15f (null=%d), ts=%04d-%02d-%02d %02d:%02d:%02d.%d (null=%d)\n",
            (long long)out_big,
            (int)null_big,
            out_dbl,
            (int)null_dbl,
            out_ts.year,
            out_ts.month,
            out_ts.day,
            out_ts.hour,
            out_ts.minute,
            out_ts.second,
            out_ts.fractional,
            (int)null_ts);
    }

    nODBC_res_free(res);

    if (!exec_sql(conn, "drop table if exists ext_types_test;", NULL)) {
        return false;
    }

    return true;
}

static bool run_i64_double_batch_test(nODBC_Conn* conn) {
    if (!exec_sql(conn, "drop table if exists i64_dbl_batch_test;", NULL)) {
        return false;
    }
    if (!exec_sql(
            conn,
            "create table i64_dbl_batch_test (id int, big_val bigint, dbl_val double precision);",
            NULL)) {
        return false;
    }

    /* 1. Batch insert using sentinel values */
    nODBC_Stmt* stmt = NULL;
    if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(i64_dbl_batch_test sentinels)")) {
        return false;
    }
    if (!check_status(
            nODBC_stmt_prepare(
                stmt,
                "insert into i64_dbl_batch_test (id, big_val, dbl_val) values (?, ?, ?);"),
            conn,
            "prepare insert i64_dbl_batch_test")) {
        nODBC_stmt_free(stmt);
        return false;
    }

    const int32_t ids_sentry[3] = {1, 2, 3};
    const int64_t bigs_sentry[3] = {5000000000LL, -1LL, 9000000000LL};
    const int64_t big_sentinel = -1LL;
    const double dbls_sentry[3] = {12.5, -999.0, 256.75};
    const double dbl_sentinel = -999.0;

    if (!check_status(
            nODBC_bind_int_batch(stmt, 0, ids_sentry, 3, NULL, NULL),
            conn,
            "bind_int_batch(0)")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(
            nODBC_bind_i64_batch(stmt, 1, bigs_sentry, 3, NULL, &big_sentinel),
            conn,
            "bind_i64_batch(1) with sentinel")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(
            nODBC_bind_double_batch(stmt, 2, dbls_sentry, 3, NULL, &dbl_sentinel),
            conn,
            "bind_double_batch(2) with sentinel")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(nODBC_stmt_transact(stmt, 3), conn, "stmt_transact(3 sentinels)")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    nODBC_stmt_free(stmt);

    /* 2. Batch insert using explicit null_flags */
    if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(i64_dbl_batch_test flags)")) {
        return false;
    }
    if (!check_status(
            nODBC_stmt_prepare(
                stmt,
                "insert into i64_dbl_batch_test (id, big_val, dbl_val) values (?, ?, ?);"),
            conn,
            "prepare insert flags")) {
        nODBC_stmt_free(stmt);
        return false;
    }

    const int32_t ids_flags[2] = {4, 5};
    const int64_t bigs_flags[2] = {7500000000LL, 123456LL};
    const bool big_nulls[2] = {false, true};
    const double dbls_flags[2] = {99.95, 1.25};
    const bool dbl_nulls[2] = {true, false};

    if (!check_status(
            nODBC_bind_int_batch(stmt, 0, ids_flags, 2, NULL, NULL),
            conn,
            "bind_int_batch(0) flags")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(
            nODBC_bind_i64_batch(stmt, 1, bigs_flags, 2, big_nulls, NULL),
            conn,
            "bind_i64_batch(1) with null_flags")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(
            nODBC_bind_double_batch(stmt, 2, dbls_flags, 2, dbl_nulls, NULL),
            conn,
            "bind_double_batch(2) with null_flags")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    if (!check_status(nODBC_stmt_transact(stmt, 2), conn, "stmt_transact(2 flags)")) {
        nODBC_stmt_free(stmt);
        return false;
    }
    nODBC_stmt_free(stmt);

    /* 3. Query back and verify all 5 rows */
    nODBC_Result* res = NULL;
    if (!exec_sql(
            conn,
            "select id, big_val, dbl_val from i64_dbl_batch_test order by id;",
            &res)) {
        return false;
    }

    printf("\ni64_dbl_batch_test rows:\n");
    for (;;) {
        bool has_row = false;
        nODBC_Status st = nODBC_res_next(res, &has_row);
        if (!check_status(st, conn, "res_next(i64_dbl_batch_test)")) {
            nODBC_res_free(res);
            return false;
        }
        if (!has_row) {
            break;
        }

        int32_t id = 0;
        int64_t big_val = 0;
        double dbl_val = 0.0;
        bool id_null = false;
        bool big_null = false;
        bool dbl_null = false;

        if (!check_status(nODBC_get_int_idx(res, 0, false, 0, &id, &id_null), conn, "get_int_idx(0)") ||
            !check_status(nODBC_get_i64_idx(res, 1, false, 0, &big_val, &big_null), conn, "get_i64_idx(1)") ||
            !check_status(nODBC_get_double_idx(res, 2, false, 0.0, &dbl_val, &dbl_null), conn, "get_double_idx(2)")) {
            nODBC_res_free(res);
            return false;
        }

        printf("  id=%d", (int)id);
        if (big_null) {
            printf("\tbig=(null)");
        } else {
            printf("\tbig=%lld", (long long)big_val);
        }
        if (dbl_null) {
            printf("\tdbl=(null)\n");
        } else {
            printf("\tdbl=%.6f\n", dbl_val);
        }
    }

    nODBC_res_free(res);

    if (!exec_sql(conn, "drop table if exists i64_dbl_batch_test;", NULL)) {
        return false;
    }

    return true;
}

static bool run_str_truncation_test(nODBC_Conn* conn) {
    const char* expected = "hello_world_truncation_check";
    const size_t expected_len = strlen(expected);

    char sql[512];
    int written = snprintf(
        sql,
        sizeof(sql),
        "SELECT '%s' AS payload",
        expected);
    if (written <= 0 || (size_t)written >= sizeof(sql)) {
        fprintf(stderr, "Failed to format truncation test SQL\n");
        return false;
    }

    nODBC_Result* res = NULL;
    if (!check_status(nODBC_exec(conn, sql, &res), conn, "truncation test exec")) {
        return false;
    }

    bool has_row = false;
    nODBC_Status st = nODBC_res_next(res, &has_row);
    if (!check_status(st, conn, "truncation test res_next") || st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a row in truncation test\n");
        nODBC_res_free(res);
        return false;
    }

    char tiny_buf[4];
    memset(tiny_buf, 'X', sizeof(tiny_buf));
    size_t out_len = 0;
    bool is_null = false;

    nODBC_Status trunc_st = nODBC_get_str_idx(
        res,
        0,
        false,
        NULL,
        tiny_buf,
        sizeof(tiny_buf),
        &out_len,
        &is_null);

    if (trunc_st != NODBC_ERR_TRUNCATED) {
        fprintf(
            stderr,
            "Expected NODBC_ERR_TRUNCATED (%d), got %d (%s)\n",
            NODBC_ERR_TRUNCATED,
            trunc_st,
            nODBC_last_error(conn));
        nODBC_res_free(res);
        return false;
    }

    if (out_len != expected_len) {
        fprintf(
            stderr,
            "Expected out_len=%zu, got %zu\n",
            expected_len,
            out_len);
        nODBC_res_free(res);
        return false;
    }

    if (is_null) {
        fprintf(stderr, "Expected is_null=false for non-null string\n");
        nODBC_res_free(res);
        return false;
    }

    if (tiny_buf[sizeof(tiny_buf) - 1] != '\0' || strlen(tiny_buf) >= sizeof(tiny_buf)) {
        fprintf(stderr, "Expected tiny_buf to be safely null-terminated\n");
        nODBC_res_free(res);
        return false;
    }

    /* Retry with exact required capacity (out_len + 1 for NUL) */
    size_t full_cap = out_len + 1;
    char* full_buf = (char*)malloc(full_cap);
    if (full_buf == NULL) {
        fprintf(stderr, "Out of memory allocating full_buf\n");
        nODBC_res_free(res);
        return false;
    }

    size_t retry_len = 0;
    bool retry_null = false;
    nODBC_Status retry_st = nODBC_get_str_idx(
        res,
        0,
        false,
        NULL,
        full_buf,
        full_cap,
        &retry_len,
        &retry_null);

    if (!check_status(retry_st, conn, "truncation retry get_str_idx")) {
        free(full_buf);
        nODBC_res_free(res);
        return false;
    }

    if (retry_len != expected_len || retry_null || strcmp(full_buf, expected) != 0) {
        fprintf(
            stderr,
            "Retry mismatch: got='%s' (len=%zu, null=%d), expected='%s' (len=%zu)\n",
            full_buf,
            retry_len,
            (int)retry_null,
            expected,
            expected_len);
        free(full_buf);
        nODBC_res_free(res);
        return false;
    }

    free(full_buf);
    nODBC_res_free(res);
    printf("String truncation test passed (out_len=%zu)\n", out_len);
    return true;
}

static bool run_str_name_truncation_test(nODBC_Conn* conn) {
    const char* col_label = "payload_col";
    const char* expected = "named_column_truncation_payload";
    const size_t expected_len = strlen(expected);

    char sql[512];
    int written = snprintf(
        sql,
        sizeof(sql),
        "SELECT '%s' AS %s",
        expected,
        col_label);
    if (written <= 0 || (size_t)written >= sizeof(sql)) {
        fprintf(stderr, "Failed to format name truncation test SQL\n");
        return false;
    }

    nODBC_Result* res = NULL;
    if (!check_status(nODBC_exec(conn, sql, &res), conn, "name truncation test exec")) {
        return false;
    }

    bool has_row = false;
    nODBC_Status st = nODBC_res_next(res, &has_row);
    if (!check_status(st, conn, "name truncation test res_next") || st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a row in name truncation test\n");
        nODBC_res_free(res);
        return false;
    }

    char tiny_buf[5];
    memset(tiny_buf, 'Z', sizeof(tiny_buf));
    size_t out_len = 0;
    bool is_null = false;

    nODBC_Status trunc_st = nODBC_get_str_name(
        res,
        col_label,
        false,
        NULL,
        tiny_buf,
        sizeof(tiny_buf),
        &out_len,
        &is_null);

    if (trunc_st != NODBC_ERR_TRUNCATED) {
        fprintf(
            stderr,
            "Expected NODBC_ERR_TRUNCATED (%d), got %d (%s)\n",
            NODBC_ERR_TRUNCATED,
            trunc_st,
            nODBC_last_error(conn));
        nODBC_res_free(res);
        return false;
    }

    if (out_len != expected_len) {
        fprintf(
            stderr,
            "Expected out_len=%zu, got %zu\n",
            expected_len,
            out_len);
        nODBC_res_free(res);
        return false;
    }

    if (is_null) {
        fprintf(stderr, "Expected is_null=false for non-null named string\n");
        nODBC_res_free(res);
        return false;
    }

    if (tiny_buf[sizeof(tiny_buf) - 1] != '\0' || strlen(tiny_buf) >= sizeof(tiny_buf)) {
        fprintf(stderr, "Expected tiny_buf to be safely null-terminated\n");
        nODBC_res_free(res);
        return false;
    }

    /* Retry with exact required capacity (out_len + 1 for NUL) */
    size_t full_cap = out_len + 1;
    char* full_buf = (char*)malloc(full_cap);
    if (full_buf == NULL) {
        fprintf(stderr, "Out of memory allocating full_buf\n");
        nODBC_res_free(res);
        return false;
    }

    size_t retry_len = 0;
    bool retry_null = false;
    nODBC_Status retry_st = nODBC_get_str_name(
        res,
        col_label,
        false,
        NULL,
        full_buf,
        full_cap,
        &retry_len,
        &retry_null);

    if (!check_status(retry_st, conn, "name truncation retry get_str_name")) {
        free(full_buf);
        nODBC_res_free(res);
        return false;
    }

    if (retry_len != expected_len || retry_null || strcmp(full_buf, expected) != 0) {
        fprintf(
            stderr,
            "Retry mismatch: got='%s' (len=%zu, null=%d), expected='%s' (len=%zu)\n",
            full_buf,
            retry_len,
            (int)retry_null,
            expected,
            expected_len);
        free(full_buf);
        nODBC_res_free(res);
        return false;
    }

    free(full_buf);
    nODBC_res_free(res);
    printf("String-by-name truncation test passed (out_len=%zu)\n", out_len);
    return true;
}

static bool run_str_name_null_fallback_test(nODBC_Conn* conn) {
    const char* col_label = "nullable_str_col";
    const char* fallback = "<fallback_null>";
    const size_t expected_len = strlen(fallback);

    const char* sql = "SELECT CAST(NULL AS VARCHAR(64)) AS nullable_str_col";

    nODBC_Result* res = NULL;
    if (!check_status(nODBC_exec(conn, sql, &res), conn, "null fallback test exec")) {
        return false;
    }

    bool has_row = false;
    nODBC_Status st = nODBC_res_next(res, &has_row);
    if (!check_status(st, conn, "null fallback test res_next") || st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a row in null fallback test\n");
        nODBC_res_free(res);
        return false;
    }

    char buf[128];
    memset(buf, 'A', sizeof(buf));
    size_t out_len = 0;
    bool is_null = false;

    nODBC_Status get_st = nODBC_get_str_name(
        res,
        col_label,
        true,
        fallback,
        buf,
        sizeof(buf),
        &out_len,
        &is_null);

    if (!check_status(get_st, conn, "get_str_name NULL with fallback")) {
        nODBC_res_free(res);
        return false;
    }

    if (!is_null) {
        fprintf(stderr, "Expected out_is_null=true for NULL column, got false\n");
        nODBC_res_free(res);
        return false;
    }

    if (out_len != expected_len || strcmp(buf, fallback) != 0) {
        fprintf(
            stderr,
            "Fallback mismatch: got='%s' (len=%zu), expected='%s' (len=%zu)\n",
            buf,
            out_len,
            fallback,
            expected_len);
        nODBC_res_free(res);
        return false;
    }

    nODBC_res_free(res);
    printf("String-by-name NULL fallback test passed (value='%s', len=%zu)\n", buf, out_len);
    return true;
}

static bool run_tx_commit_persistence_test(const char* conn_str) {
    bool ok = false;
    nODBC_Conn* write_conn = NULL;
    nODBC_Conn* read_conn = NULL;
    nODBC_Tx* tx = NULL;
    nODBC_Result* res = NULL;

    const char* drop_sql = "DROP TABLE IF EXISTS tx_commit_persist_test";
    const char* create_sql =
        "CREATE TABLE tx_commit_persist_test ("
        "  id INTEGER,"
        "  label VARCHAR(64)"
        ")";
    const char* insert_sql =
        "INSERT INTO tx_commit_persist_test (id, label) VALUES (42, 'committed_across_conn')";
    const char* count_sql =
        "SELECT COUNT(*) AS cnt FROM tx_commit_persist_test WHERE id = 42 AND label = 'committed_across_conn'";

    if (!check_status(
            nODBC_connect(conn_str, false, 0, &write_conn),
            NULL,
            "tx commit test write_conn connect")) {
        goto cleanup;
    }

    if (!check_status(nODBC_exec(write_conn, drop_sql, &res), write_conn, "drop test table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_exec(write_conn, create_sql, &res), write_conn, "create test table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_tx_begin(write_conn, &tx), write_conn, "tx_begin")) {
        goto cleanup;
    }

    if (!check_status(nODBC_exec(write_conn, insert_sql, &res), write_conn, "insert inside tx")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_tx_commit(tx), write_conn, "tx_commit")) {
        goto cleanup;
    }
    nODBC_tx_free(tx);
    tx = NULL;

    /* Open a fresh connection to verify durability outside the writer connection */
    if (!check_status(
            nODBC_connect(conn_str, false, 0, &read_conn),
            NULL,
            "tx commit test read_conn connect")) {
        goto cleanup;
    }

    if (!check_status(nODBC_exec(read_conn, count_sql, &res), read_conn, "select committed row")) {
        goto cleanup;
    }

    bool has_row = false;
    nODBC_Status next_st = nODBC_res_next(res, &has_row);
    if (!check_status(next_st, read_conn, "res_next on count") || next_st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a count row after nODBC_tx_commit\n");
        goto cleanup;
    }

    int32_t cnt = 0;
    bool is_null = false;
    if (!check_status(
            nODBC_get_int_name(res, "cnt", false, 0, &cnt, &is_null),
            read_conn,
            "get_int_name(cnt)")) {
        goto cleanup;
    }

    if (is_null || cnt != 1) {
        fprintf(
            stderr,
            "Expected committed row count=1 across connections, got %d (null=%d)\n",
            (int)cnt,
            (int)is_null);
        goto cleanup;
    }

    nODBC_res_free(res);
    res = NULL;

    /* Clean up the temporary table */
    if (!check_status(nODBC_exec(read_conn, drop_sql, &res), read_conn, "cleanup drop test table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    printf("Transaction commit persistence test passed across connections\n");
    ok = true;

cleanup:
    if (res != NULL) {
        nODBC_res_free(res);
    }
    if (tx != NULL) {
        nODBC_tx_free(tx);
    }
    if (read_conn != NULL) {
        nODBC_disconnect(read_conn);
    }
    if (write_conn != NULL) {
        nODBC_disconnect(write_conn);
    }
    return ok;
}

static bool run_tx_rollback_discards_test(nODBC_Conn* conn) {
    bool ok = false;
    nODBC_Tx* tx = NULL;
    nODBC_Result* res = NULL;

    const char* drop_sql = "DROP TABLE IF EXISTS tx_rollback_discard_test";
    const char* create_sql =
        "CREATE TABLE tx_rollback_discard_test ("
        "  id INTEGER,"
        "  label VARCHAR(64)"
        ")";
    const char* seed_sql =
        "INSERT INTO tx_rollback_discard_test (id, label) VALUES (1, 'initial_row')";
    const char* uncommitted_insert_sql =
        "INSERT INTO tx_rollback_discard_test (id, label) VALUES (2, 'rolled_back_row')";
    const char* uncommitted_update_sql =
        "UPDATE tx_rollback_discard_test SET label = 'mutated_before_rollback' WHERE id = 1";
    const char* count_sql =
        "SELECT COUNT(*) AS cnt FROM tx_rollback_discard_test";
    const char* initial_label_sql =
        "SELECT label FROM tx_rollback_discard_test WHERE id = 1";

    if (!check_status(nODBC_exec(conn, drop_sql, &res), conn, "rollback test drop table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_exec(conn, create_sql, &res), conn, "rollback test create table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_exec(conn, seed_sql, &res), conn, "rollback test seed row")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_tx_begin(conn, &tx), conn, "rollback test tx_begin")) {
        goto cleanup;
    }

    if (!check_status(
            nODBC_exec(conn, uncommitted_insert_sql, &res),
            conn,
            "uncommitted insert inside tx")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(
            nODBC_exec(conn, uncommitted_update_sql, &res),
            conn,
            "uncommitted update inside tx")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    if (!check_status(nODBC_tx_rollback(tx), conn, "tx_rollback")) {
        goto cleanup;
    }
    nODBC_tx_free(tx);
    tx = NULL;

    /* Verify row count remained 1 (rolled-back insert discarded) */
    if (!check_status(nODBC_exec(conn, count_sql, &res), conn, "select count after rollback")) {
        goto cleanup;
    }

    bool has_row = false;
    nODBC_Status next_st = nODBC_res_next(res, &has_row);
    if (!check_status(next_st, conn, "res_next on rollback count") || next_st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a count row after nODBC_tx_rollback\n");
        goto cleanup;
    }

    int32_t cnt = 0;
    bool is_null = false;
    if (!check_status(
            nODBC_get_int_name(res, "cnt", false, 0, &cnt, &is_null),
            conn,
            "get_int_name(cnt) after rollback")) {
        goto cleanup;
    }

    if (is_null || cnt != 1) {
        fprintf(
            stderr,
            "Expected row count=1 after rollback, got %d (null=%d)\n",
            (int)cnt,
            (int)is_null);
        goto cleanup;
    }

    nODBC_res_free(res);
    res = NULL;

    /* Verify seeded row label remained 'initial_row' (rolled-back update discarded) */
    if (!check_status(
            nODBC_exec(conn, initial_label_sql, &res),
            conn,
            "select initial label after rollback")) {
        goto cleanup;
    }

    has_row = false;
    next_st = nODBC_res_next(res, &has_row);
    if (!check_status(next_st, conn, "res_next on initial label") || next_st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected seeded row after nODBC_tx_rollback\n");
        goto cleanup;
    }

    char label_buf[128] = {0};
    size_t label_len = 0;
    bool label_null = false;
    if (!check_status(
            nODBC_get_str_name(
                res,
                "label",
                false,
                NULL,
                label_buf,
                sizeof(label_buf),
                &label_len,
                &label_null),
            conn,
            "get_str_name(label) after rollback")) {
        goto cleanup;
    }

    if (label_null || strcmp(label_buf, "initial_row") != 0) {
        fprintf(
            stderr,
            "Expected label='initial_row' after rollback, got '%s' (null=%d, len=%zu)\n",
            label_buf,
            (int)label_null,
            label_len);
        goto cleanup;
    }

    nODBC_res_free(res);
    res = NULL;

    /* Clean up temporary table */
    if (!check_status(nODBC_exec(conn, drop_sql, &res), conn, "rollback test cleanup drop table")) {
        goto cleanup;
    }
    nODBC_res_free(res);
    res = NULL;

    printf("Transaction rollback test passed (uncommitted changes discarded)\n");
    ok = true;

cleanup:
    if (res != NULL) {
        nODBC_res_free(res);
    }
    if (tx != NULL) {
        nODBC_tx_free(tx);
    }
    return ok;
}

static bool run_null_and_invalid_arg_test(nODBC_Conn* valid_conn) {
    bool ok = false;
    nODBC_Result* res = NULL;
    nODBC_Tx* tx = NULL;

    /* 1. NULL connection handle checks */
    nODBC_Status st = nODBC_disconnect(NULL);
    if (st != NODBC_OK) {
        fprintf(stderr, "Expected nODBC_disconnect(NULL) to return NODBC_OK, got %d\n", st);
        goto cleanup;
    }

    char buf[64] = {0};
    size_t out_len = 999;
    bool is_null = true;

    st = nODBC_driver_name(NULL, buf, sizeof(buf), &out_len);
    if (st == NODBC_OK || out_len != 0) {
        fprintf(
            stderr,
            "Expected error and out_len=0 from nODBC_driver_name(NULL, ...), got st=%d len=%zu\n",
            st,
            out_len);
        goto cleanup;
    }

    st = nODBC_exec(NULL, "SELECT 1", &res);
    if (st == NODBC_OK || res != NULL) {
        fprintf(stderr, "Expected error from nODBC_exec(NULL, ...), got st=%d\n", st);
        if (res != NULL) {
            nODBC_res_free(res);
            res = NULL;
        }
        goto cleanup;
    }

    st = nODBC_tx_begin(NULL, &tx);
    if (st == NODBC_OK || tx != NULL) {
        fprintf(stderr, "Expected error from nODBC_tx_begin(NULL, ...), got st=%d\n", st);
        if (tx != NULL) {
            nODBC_tx_free(tx);
            tx = NULL;
        }
        goto cleanup;
    }

    /* 2. Invalid arguments and NULL out_res support on a valid connection */
    st = nODBC_exec(valid_conn, NULL, &res);
    if (st == NODBC_OK || res != NULL) {
        fprintf(stderr, "Expected error from nODBC_exec(conn, NULL, ...), got st=%d\n", st);
        if (res != NULL) {
            nODBC_res_free(res);
            res = NULL;
        }
        goto cleanup;
    }

    /* out_res == NULL is allowed when discarding the result set */
    st = nODBC_exec(valid_conn, "SELECT 1", NULL);
    if (!check_status(st, valid_conn, "exec with NULL out_res")) {
        goto cleanup;
    }

    st = nODBC_tx_begin(valid_conn, NULL);
    if (st == NODBC_OK) {
        fprintf(stderr, "Expected error from nODBC_tx_begin(conn, NULL), got NODBC_OK\n");
        goto cleanup;
    }

    st = nODBC_tx_commit(NULL);
    if (st == NODBC_OK) {
        fprintf(stderr, "Expected error from nODBC_tx_commit(NULL), got NODBC_OK\n");
        goto cleanup;
    }

    st = nODBC_tx_rollback(NULL);
    if (st == NODBC_OK) {
        fprintf(stderr, "Expected error from nODBC_tx_rollback(NULL), got NODBC_OK\n");
        goto cleanup;
    }

    /* Safe to call nODBC_tx_free(NULL) and nODBC_res_free(NULL) */
    nODBC_tx_free(NULL);
    nODBC_res_free(NULL);

    /* 3. NULL result handle and NULL column name checks */
    st = nODBC_res_column_name(NULL, 0, buf, sizeof(buf), &out_len);
    if (st == NODBC_OK || out_len != 0) {
        fprintf(
            stderr,
            "Expected error and out_len=0 from nODBC_res_column_name(NULL, ...), got st=%d len=%zu\n",
            st,
            out_len);
        goto cleanup;
    }

    out_len = 999;
    is_null = true;
    st = nODBC_get_str_idx(NULL, 0, false, NULL, buf, sizeof(buf), &out_len, &is_null);
    if (st == NODBC_OK || out_len != 0 || is_null) {
        fprintf(
            stderr,
            "Expected error from nODBC_get_str_idx(NULL, ...), got st=%d len=%zu null=%d\n",
            st,
            out_len,
            (int)is_null);
        goto cleanup;
    }

    st = nODBC_get_str_name(NULL, "col", false, NULL, buf, sizeof(buf), &out_len, &is_null);
    if (st == NODBC_OK || out_len != 0 || is_null) {
        fprintf(
            stderr,
            "Expected error from nODBC_get_str_name(NULL, ...), got st=%d len=%zu null=%d\n",
            st,
            out_len,
            (int)is_null);
        goto cleanup;
    }

    /* Query a valid 1-row result to test NULL column name, out-of-range index, and NULL optional out pointers */
    st = nODBC_exec(valid_conn, "SELECT 'abc' AS col", &res);
    if (!check_status(st, valid_conn, "invalid arg test exec")) {
        goto cleanup;
    }

    bool has_row = false;
    st = nODBC_res_next(res, &has_row);
    if (!check_status(st, valid_conn, "invalid arg test res_next") || st == NODBC_NO_DATA || !has_row) {
        fprintf(stderr, "Expected a row in invalid arg test\n");
        goto cleanup;
    }

    st = nODBC_get_str_name(res, NULL, false, NULL, buf, sizeof(buf), &out_len, &is_null);
    if (st == NODBC_OK || out_len != 0 || is_null) {
        fprintf(
            stderr,
            "Expected error from nODBC_get_str_name(res, NULL, ...), got st=%d len=%zu null=%d\n",
            st,
            out_len,
            (int)is_null);
        goto cleanup;
    }

    out_len = 999;
    is_null = true;
    st = nODBC_get_str_idx(res, 99, false, NULL, buf, sizeof(buf), &out_len, &is_null);
    if (st == NODBC_OK || out_len != 0 || is_null) {
        fprintf(
            stderr,
            "Expected error from nODBC_get_str_idx out-of-range col, got st=%d len=%zu null=%d\n",
            st,
            out_len,
            (int)is_null);
        goto cleanup;
    }

    /* Optional out_len and out_is_null pointers may be NULL */
    st = nODBC_get_str_idx(res, 0, false, NULL, buf, sizeof(buf), NULL, NULL);
    if (!check_status(st, valid_conn, "get_str_idx with NULL out_len and out_is_null")) {
        goto cleanup;
    }
    if (strcmp(buf, "abc") != 0) {
        fprintf(stderr, "Expected buf='abc', got '%s'\n", buf);
        goto cleanup;
    }

    nODBC_res_free(res);
    res = NULL;

    printf("NULL handle and invalid argument test passed\n");
    ok = true;

cleanup:
    if (res != NULL) {
        nODBC_res_free(res);
    }
    if (tx != NULL) {
        nODBC_tx_free(tx);
    }
    return ok;
}

/*
 * API contract tests: UTF-8-safe truncation, length queries, error reporting,
 * unknown columns, by-name date access, status strings and repeated rebinding.
 */
#define EXPECT(cond, ...)                                  \
    do {                                                   \
        if (!(cond)) {                                     \
            fprintf(stderr, "[FAIL] %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                  \
            fputc('\n', stderr);                           \
            goto fail;                                     \
        }                                                  \
    } while (0)

static bool run_api_contract_test(nODBC_Conn* conn) {
    nODBC_Result* res = NULL;
    nODBC_Stmt* stmt = NULL;
    bool has_row = false;
    char buf[16];
    size_t len = 0;
    bool is_null = true;
    nODBC_Status st;

    /* "h\xC3\xA9llo" is "hello" with an e-acute (2 bytes): 6 bytes in total. */
    EXPECT(nODBC_exec(conn, "DROP TABLE IF EXISTS api_test", NULL) == NODBC_OK, "drop api_test");
    EXPECT(nODBC_exec(conn, "CREATE TABLE api_test (word VARCHAR(32), d DATE, n INTEGER)", NULL) == NODBC_OK,
           "create api_test: %s", nODBC_last_error(conn));
    EXPECT(nODBC_exec(conn, "INSERT INTO api_test VALUES ('h\xC3\xA9llo', '2024-02-29', NULL)", NULL) == NODBC_OK,
           "insert api_test: %s", nODBC_last_error(conn));
    EXPECT(nODBC_exec(conn, "SELECT word, d, n FROM api_test", &res) == NODBC_OK,
           "exec: %s", nODBC_last_error(conn));
    EXPECT(nODBC_res_next(res, &has_row) == NODBC_OK && has_row, "expected a row");

    /* Length query with no buffer. */
    st = nODBC_get_str_idx(res, 0, false, NULL, NULL, 0, &len, &is_null);
    EXPECT(st == NODBC_ERR_TRUNCATED && len == 6 && !is_null,
           "length query: st=%d len=%zu", st, len);

    /* A 3-byte buffer fits "h" + 2 bytes, but must not split the 2-byte sequence. */
    memset(buf, 'X', sizeof(buf));
    st = nODBC_get_str_idx(res, 0, false, NULL, buf, 3, &len, NULL);
    EXPECT(st == NODBC_ERR_TRUNCATED && len == 6 && strcmp(buf, "h") == 0,
           "utf8 truncation: st=%d len=%zu buf='%s'", st, len, buf);

    /* Retry with the reported size reads the same cell again. */
    st = nODBC_get_str_idx(res, 0, false, NULL, buf, len + 1, &len, NULL);
    EXPECT(st == NODBC_OK && strcmp(buf, "h\xC3\xA9llo") == 0, "retry: st=%d buf='%s'", st, buf);

    /* Integer fallback on NULL, and no fallback. */
    {
        int32_t v = 0;
        st = nODBC_get_int_name(res, "n", true, -7, &v, &is_null);
        EXPECT(st == NODBC_OK && is_null && v == -7, "int fallback: st=%d v=%d", st, (int)v);
        st = nODBC_get_int_name(res, "n", false, -7, &v, &is_null);
        EXPECT(st == NODBC_OK && is_null && v == 0, "int no fallback: st=%d v=%d", st, (int)v);
    }

    /* Date by name. */
    {
        nODBC_Date d = {0, 0, 0};
        st = nODBC_get_date_name(res, "d", &d, &is_null);
        EXPECT(st == NODBC_OK && !is_null && d.year == 2024 && d.month == 2 && d.day == 29,
               "date by name: st=%d %d-%d-%d (%s)", st, (int)d.year, (int)d.month, (int)d.day,
               nODBC_last_error(conn));
    }

    /* Unknown column name is an argument error with a message. */
    {
        int32_t v = 123;
        st = nODBC_get_int_name(res, "no_such_column", false, 0, &v, NULL);
        EXPECT(st == NODBC_ERR_INVALID_ARG && v == 0, "unknown column: st=%d", st);
        EXPECT(nODBC_last_error(conn)[0] != '\0', "unknown column: empty error message");
    }

    nODBC_res_free(res);
    res = NULL;
    EXPECT(nODBC_exec(conn, "DROP TABLE api_test", NULL) == NODBC_OK, "drop api_test");

    /* A failed connect is reported through nODBC_last_error(NULL). */
    {
        nODBC_Conn* bad = (nODBC_Conn*)&st; /* must be reset to NULL */
        st = nODBC_connect("Driver={No Such Driver 9f3c};", false, 0, &bad);
        EXPECT(st == NODBC_ERR_DB && bad == NULL, "bad connect: st=%d", st);
        EXPECT(nODBC_last_error(NULL)[0] != '\0', "bad connect: empty thread error");
    }

    EXPECT(strcmp(nODBC_status_str(NODBC_ERR_TRUNCATED), "NODBC_ERR_TRUNCATED") == 0, "status_str");
    EXPECT(strcmp(nODBC_status_str((nODBC_Status)42), "NODBC_UNKNOWN_STATUS") == 0, "status_str unknown");

    /* Rebinding the same parameters many times on one prepared statement. */
    EXPECT(nODBC_exec(conn, "DROP TABLE IF EXISTS rebind_test", NULL) == NODBC_OK, "drop");
    EXPECT(nODBC_exec(conn, "CREATE TABLE rebind_test (i INTEGER, s TEXT)", NULL) == NODBC_OK, "create");
    EXPECT(nODBC_stmt_new(conn, &stmt) == NODBC_OK, "stmt_new");
    EXPECT(nODBC_stmt_prepare(stmt, "INSERT INTO rebind_test (i, s) VALUES (?, ?)") == NODBC_OK, "prepare");
    for (int32_t i = 0; i < 500; ++i) {
        char text[16];
        snprintf(text, sizeof(text), "row%d", (int)i);
        EXPECT(nODBC_bind_int(stmt, 0, i) == NODBC_OK, "bind_int %d", (int)i);
        EXPECT(nODBC_bind_str(stmt, 1, text) == NODBC_OK, "bind_str %d", (int)i);
        EXPECT(nODBC_stmt_exec(stmt, 1, NULL) == NODBC_OK, "exec %d: %s", (int)i, nODBC_last_error(conn));
    }
    nODBC_stmt_free(stmt);
    stmt = NULL;

    EXPECT(nODBC_exec(conn, "SELECT COUNT(*), SUM(i), MAX(s) FROM rebind_test", &res) == NODBC_OK, "count");
    EXPECT(nODBC_res_next(res, &has_row) == NODBC_OK && has_row, "count row");
    {
        int64_t count = 0, sum = 0;
        EXPECT(nODBC_get_i64_idx(res, 0, false, 0, &count, NULL) == NODBC_OK && count == 500,
               "count=%lld", (long long)count);
        EXPECT(nODBC_get_i64_idx(res, 1, false, 0, &sum, NULL) == NODBC_OK && sum == 499 * 500 / 2,
               "sum=%lld", (long long)sum);
        EXPECT(nODBC_get_str_idx(res, 2, false, NULL, buf, sizeof(buf), NULL, NULL) == NODBC_OK &&
                   strcmp(buf, "row99") == 0,
               "max(s)='%s'", buf);
    }
    nODBC_res_free(res);
    res = NULL;
    EXPECT(nODBC_exec(conn, "DROP TABLE rebind_test", NULL) == NODBC_OK, "drop");

    printf("API contract test passed\n");
    return true;

fail:
    nODBC_res_free(res);
    nODBC_stmt_free(stmt);
    return false;
}

static bool run_test(const char* connection_string) {
    bool ok = false;
    nODBC_Conn* conn = NULL;

    /* Establishing connections */
    if (!check_status(nODBC_connect(connection_string, false, 0, &conn), NULL, "connect")) {
        goto cleanup;
    }

    if (!run_api_contract_test(conn)) {
        goto cleanup;
    }

    if (!run_str_truncation_test(conn)) {
        goto cleanup;
    }

    if (!run_str_name_truncation_test(conn)) {
        goto cleanup;
    }

    if (!run_str_name_null_fallback_test(conn)) {
        goto cleanup;
    }

    char drv_name[256] = {0};
    size_t drv_len = 0;
    if (!check_status(
            nODBC_driver_name(conn, drv_name, sizeof(drv_name), &drv_len),
            conn,
            "driver_name")) {
        goto cleanup;
    }
    printf("Connected with driver %s (len=%zu)\n", drv_name, drv_len);

    if (!run_tx_commit_persistence_test(connection_string)) {
        goto cleanup;
    }

    if (!run_tx_rollback_discards_test(conn)) {
        goto cleanup;
    }

    if (!run_null_and_invalid_arg_test(conn)) {
        goto cleanup;
    }

    /* Setup */
    if (!exec_sql(conn, "drop table if exists simple_test;", NULL)) goto cleanup;
    if (!exec_sql(conn, "create table simple_test (a int, b varchar(10));", NULL)) goto cleanup;

    /* Direct execution */
    {
        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "insert into simple_test values (1, 'one');", NULL)) goto cleanup;
        if (!exec_sql(conn, "insert into simple_test values (2, 'two');", NULL)) goto cleanup;
        if (!exec_sql(conn, "insert into simple_test values (3, 'tri');", NULL)) goto cleanup;
        if (!exec_sql(conn, "insert into simple_test (b) values ('z');", NULL)) goto cleanup;
        if (!exec_sql(conn, "select * from simple_test;", &res)) goto cleanup;
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        if (!shown) goto cleanup;
    }

    /* Accessing results by name, or column number */
    {
        nODBC_Result* res = NULL;
        if (!exec_sql(
                conn,
                "select a as first, b as second from simple_test where a = 1;",
                &res)) {
            goto cleanup;
        }
        bool has_row = false;
        nODBC_Status st = nODBC_res_next(res, &has_row);
        if (!check_status(st, conn, "select first/second next")) {
            nODBC_res_free(res);
            goto cleanup;
        }
        if (has_row) {
            int32_t first_val = 0;
            char second_val[256] = {0};
            size_t second_len = 0;
            bool is_null = false;

            if (!check_status(
                    nODBC_get_int_name(res, "first", false, 0, &first_val, &is_null),
                    conn,
                    "get_int_name(\"first\")") ||
                !check_status(
                    nODBC_get_str_name(res, "second", false, NULL, second_val, sizeof(second_val), &second_len, &is_null),
                    conn,
                    "get_str_name(\"second\")")) {
                nODBC_res_free(res);
                return false;
            }

            printf("\n%d, %s\n", (int)first_val, second_val);
        }
        nODBC_res_free(res);
    }

    /* Binding parameters */
    {
        nODBC_Stmt* stmt = NULL;
        if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(simple_test)")) goto cleanup;

        /* Inserting values */
        if (!check_status(
                nODBC_stmt_prepare(stmt, "insert into simple_test (a, b) values (?, ?);"),
                conn,
                "prepare insert single")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        const int32_t eight_int = 8;
        if (!check_status(nODBC_bind_int(stmt, 0, eight_int), conn, "bind_int(0, 8)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_bind_str(stmt, 1, "eight"), conn, "bind_str(1, eight)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_exec(stmt, 1, NULL), conn, "stmt_exec single")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        /* Inserting null values */
        if (!check_status(
                nODBC_stmt_prepare(stmt, "insert into simple_test (a, b) values (?, ?);"),
                conn,
                "prepare insert single null")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_bind_null(stmt, 0, 1), conn, "bind_null(0, 1)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_bind_null(stmt, 1, 1), conn, "bind_null(1, 1)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_exec(stmt, 1, NULL), conn, "stmt_exec single null")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        /* Inserting multiple null values */
        if (!check_status(
                nODBC_stmt_prepare(stmt, "insert into simple_test (a, b) values (?, ?);"),
                conn,
                "prepare insert multi null")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_bind_null(stmt, 0, 2), conn, "bind_null(0, 2)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_bind_null(stmt, 1, 2), conn, "bind_null(1, 2)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_exec(stmt, 2, NULL), conn, "stmt_exec multi null")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        /* Query with prepared statement */
        if (!check_status(
                nODBC_stmt_prepare(stmt, "select * from simple_test;"),
                conn,
                "prepare select simple_test")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        nODBC_Result* res = NULL;
        if (!check_status(nODBC_stmt_exec(stmt, 1, &res), conn, "stmt_exec select")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        nODBC_stmt_free(stmt);
        if (!shown) goto cleanup;
    }

    /* Transactions (rolled back automatically on free if not committed) */
    {
        printf("\ndeleting all rows ... ");
        fflush(stdout);

        nODBC_Tx* tx = NULL;
        if (!check_status(nODBC_tx_begin(conn, &tx), conn, "tx_begin")) goto cleanup;
        if (!exec_sql(conn, "delete from simple_test;", NULL)) {
            nODBC_tx_free(tx);
            goto cleanup;
        }
        nODBC_tx_free(tx); /* Intentional rollback */

        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "select count(1) from simple_test;", &res)) goto cleanup;
        bool has_row = false;
        nODBC_Status st = nODBC_res_next(res, &has_row);
        if (!check_status(st, conn, "count next")) {
            nODBC_res_free(res);
            goto cleanup;
        }
        if (has_row) {
            int32_t count = 0;
            bool is_null = false;
            if (!check_status(
                    nODBC_get_int_idx(res, 0, false, 0, &count, &is_null),
                    conn,
                    "get count")) {
                nODBC_res_free(res);
                goto cleanup;
            }
            printf("still have %d rows!\n", count);
        }
        nODBC_res_free(res);
    }

    /* Batch inserting */
    {
        if (!exec_sql(conn, "drop table if exists batch_test;", NULL)) goto cleanup;
        if (!exec_sql(
                conn,
                "create table batch_test (x varchar(10), x2 varchar(10), y int, z float);",
                NULL)) {
            goto cleanup;
        }

        nODBC_Stmt* stmt = NULL;
        if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(batch_test)")) goto cleanup;
        if (!check_status(
                nODBC_stmt_prepare(
                    stmt, "insert into batch_test (x, x2, y, z) values (?, ?, ?, ?);"),
                conn,
                "prepare batch insert")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        const size_t elements = 4;
        char xdata[4][10] = {"this", "is", "a", "test"};
        char x2data[4][10] = {"this", "is", "a", "test"};
        const int32_t ydata[4] = {1, 2, 3, 4};
        const float zdata[4] = {1.1f, 2.2f, 3.3f, 4.4f};

        if (!check_status(
                nODBC_bind_str_rows(stmt, 0, xdata, elements, sizeof(xdata[0]), NULL, NULL),
                conn,
                "bind_str_rows(0)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(
                nODBC_bind_str_rows(stmt, 1, x2data, elements, sizeof(x2data[0]), NULL, NULL),
                conn,
                "bind_str_rows(1)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(
                nODBC_bind_int_batch(stmt, 2, ydata, elements, NULL, NULL),
                conn,
                "bind_int_batch(2)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(
                nODBC_bind_float_batch(stmt, 3, zdata, elements, NULL),
                conn,
                "bind_float_batch(3)")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_transact(stmt, elements), conn, "stmt_transact")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        nODBC_stmt_free(stmt);

        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "select * from batch_test;", &res)) goto cleanup;
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        if (!shown) goto cleanup;

        if (!exec_sql(conn, "drop table if exists batch_test;", NULL)) goto cleanup;
    }

    /* Dates and Times */
    {
        if (!exec_sql(conn, "drop table if exists date_test;", NULL)) goto cleanup;
        if (!exec_sql(conn, "create table date_test (x datetime);", NULL)) goto cleanup;
        if (!exec_sql(conn, "insert into date_test values (current_timestamp);", NULL)) goto cleanup;

        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "select * from date_test;", &res)) goto cleanup;
        bool has_row = false;
        nODBC_Status st = nODBC_res_next(res, &has_row);
        if (!check_status(st, conn, "date_test next")) {
            nODBC_res_free(res);
            goto cleanup;
        }
        if (has_row) {
            nODBC_Date d = {0};
            bool is_null = false;
            if (!check_status(
                    nODBC_get_date_idx(res, 0, &d, &is_null),
                    conn,
                    "get_date_idx(0)")) {
                nODBC_res_free(res);
                goto cleanup;
            }
            printf("\n%d-%d-%d\n", d.year, d.month, d.day);
        }
        nODBC_res_free(res);

        if (!exec_sql(conn, "select * from date_test;", &res)) goto cleanup;
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        if (!shown) goto cleanup;

        if (!exec_sql(conn, "drop table if exists date_test;", NULL)) goto cleanup;
    }

    /* Inserting NULL values with a sentry */
    {
        nODBC_Stmt* stmt = NULL;
        if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(sentry)")) goto cleanup;
        if (!check_status(
                nODBC_stmt_prepare(stmt, "insert into simple_test (a, b) values (?, ?);"),
                conn,
                "prepare sentry insert")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        const size_t elements = 5;
        const int32_t a_null = 0;
        const char* const b_null = "";
        const int32_t a_data[5] = {0, 88, 0, 0, 0};
        char b_data[5][10] = {"", "non-null", "", "", ""};

        if (!check_status(
                nODBC_bind_int_batch(stmt, 0, a_data, elements, NULL, &a_null),
                conn,
                "bind_int_batch sentry")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(
                nODBC_bind_str_rows(stmt, 1, b_data, elements, sizeof(b_data[0]), NULL, b_null),
                conn,
                "bind_str_rows sentry")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_exec(stmt, elements, NULL), conn, "stmt_exec sentry")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        nODBC_stmt_free(stmt);

        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "select * from simple_test;", &res)) goto cleanup;
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        if (!shown) goto cleanup;
    }

    /* Inserting NULL values with flags */
    {
        nODBC_Stmt* stmt = NULL;
        if (!check_status(nODBC_stmt_new(conn, &stmt), conn, "stmt_new(flags)")) goto cleanup;
        if (!check_status(
                nODBC_stmt_prepare(stmt, "insert into simple_test (a, b) values (?, ?);"),
                conn,
                "prepare flags insert")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }

        const size_t elements = 2;
        const int32_t a_data[2] = {0, 42};
        char b_data[2][10] = {"", "every"};
        const bool nulls[2] = {true, false};

        if (!check_status(
                nODBC_bind_int_batch(stmt, 0, a_data, elements, nulls, NULL),
                conn,
                "bind_int_batch flags")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(
                nODBC_bind_str_rows(stmt, 1, b_data, elements, sizeof(b_data[0]), nulls, NULL),
                conn,
                "bind_str_rows flags")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        if (!check_status(nODBC_stmt_exec(stmt, elements, NULL), conn, "stmt_exec flags")) {
            nODBC_stmt_free(stmt);
            goto cleanup;
        }
        nODBC_stmt_free(stmt);

        nODBC_Result* res = NULL;
        if (!exec_sql(conn, "select * from simple_test;", &res)) goto cleanup;
        bool shown = show_results(conn, res);
        nODBC_res_free(res);
        if (!shown) goto cleanup;
    }

    /* Extended types: int64_t, double, and timestamp */
    if (!run_extended_types_test(conn)) {
        goto cleanup;
    }

    if (!run_i64_double_batch_test(conn)) {
        goto cleanup;
    }

    /* Cleanup */
    if (!exec_sql(conn, "drop table if exists simple_test;", NULL)) goto cleanup;

    ok = true;

cleanup:
    nODBC_disconnect(conn);
    return ok;
}

/* Exit code that CTest treats as "skipped" (see SKIP_RETURN_CODE in CMakeLists.txt). */
#define TEST_SKIPPED 77

static void usage(FILE* out, const char* binary_name) {
    fprintf(
        out,
        "usage: %s [connection_string]\n"
        "If no argument is given, NANODBC_TEST_CONN_STR or NODBC_TEST_CONN_STR is used.\n",
        binary_name);
}

int main(int argc, char* argv[]) {
    const char* conn_str = NULL;

    if (argc == 2) {
        conn_str = argv[1];
    } else if (argc == 1) {
        conn_str = getenv("NANODBC_TEST_CONN_STR");
        if (conn_str == NULL || conn_str[0] == '\0') {
            conn_str = getenv("NODBC_TEST_CONN_STR");
        }
        if (conn_str == NULL || conn_str[0] == '\0') {
            printf("Skipping: no connection string (set NANODBC_TEST_CONN_STR or pass one as an argument)\n");
            return TEST_SKIPPED;
        }
    } else {
        const char* slash = strrchr(argv[0], '/');
        usage(stderr, slash ? slash + 1 : argv[0]);
        return EXIT_FAILURE;
    }

    return run_test(conn_str) ? EXIT_SUCCESS : EXIT_FAILURE;
}
