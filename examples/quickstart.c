/*
 * nanodbc_c quickstart: connect, create a table, insert with a prepared
 * statement, and read the rows back.
 *
 * usage: quickstart "Driver=SQLite3;Database=/tmp/quickstart.db;"
 */
#include "nanodbc_c.h"

#include <stdio.h>
#include <stdlib.h>

/* Prints the error for a failed call and jumps to cleanup. */
#define CHECK(call)                                                          \
    do {                                                                     \
        nODBC_Status st_ = (call);                                           \
        if (st_ != NODBC_OK && st_ != NODBC_NO_DATA) {                       \
            fprintf(stderr, "%s failed: %s: %s\n", #call,                    \
                    nODBC_status_str(st_), nODBC_last_error(conn));          \
            goto cleanup;                                                    \
        }                                                                    \
    } while (0)

int main(int argc, char** argv) {
    nODBC_Conn* conn = NULL;
    nODBC_Stmt* stmt = NULL;
    nODBC_Result* res = NULL;
    int rc = EXIT_FAILURE;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <odbc-connection-string>\n", argv[0]);
        return EXIT_FAILURE;
    }

    CHECK(nODBC_connect(argv[1], false, 0, &conn));

    CHECK(nODBC_exec(conn, "DROP TABLE IF EXISTS people", NULL));
    CHECK(nODBC_exec(conn, "CREATE TABLE people (id INTEGER, name VARCHAR(64), score DOUBLE)", NULL));

    /* Insert three rows in one batch; the third score is NULL. */
    {
        const int32_t ids[3] = {1, 2, 3};
        const char names[3][16] = {"Ada", "Grace", "Linus"};
        const double scores[3] = {9.5, 8.75, 0.0};
        const bool score_null[3] = {false, false, true};

        CHECK(nODBC_stmt_new(conn, &stmt));
        CHECK(nODBC_stmt_prepare(stmt, "INSERT INTO people (id, name, score) VALUES (?, ?, ?)"));
        CHECK(nODBC_bind_int_batch(stmt, 0, ids, 3, NULL, NULL));
        CHECK(nODBC_bind_str_rows(stmt, 1, names, 3, sizeof names[0], NULL, NULL));
        CHECK(nODBC_bind_double_batch(stmt, 2, scores, 3, score_null, NULL));
        CHECK(nODBC_stmt_exec(stmt, 3, NULL));
    }

    /* Read them back. */
    CHECK(nODBC_exec(conn, "SELECT id, name, score FROM people ORDER BY id", &res));
    for (;;) {
        bool has_row = false;
        int32_t id = 0;
        char name[64];
        double score = 0.0;
        bool score_is_null = false;

        CHECK(nODBC_res_next(res, &has_row));
        if (!has_row) {
            break;
        }
        CHECK(nODBC_get_int_idx(res, 0, false, 0, &id, NULL));
        CHECK(nODBC_get_str_name(res, "name", false, NULL, name, sizeof name, NULL, NULL));
        CHECK(nODBC_get_double_name(res, "score", true, -1.0, &score, &score_is_null));

        printf("%d %-6s %6.2f%s\n", (int)id, name, score, score_is_null ? " (NULL)" : "");
    }

    rc = EXIT_SUCCESS;

cleanup:
    nODBC_res_free(res);
    nODBC_stmt_free(stmt);
    nODBC_disconnect(conn);
    return rc;
}
