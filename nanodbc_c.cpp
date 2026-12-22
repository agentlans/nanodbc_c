// C ABI over nodbc_c_adapter. Responsibilities of this file:
//   - validate C arguments and reset out-parameters,
//   - convert between C and adapter types (including applying NULL fallbacks),
//   - guarantee that no C++ exception crosses the extern "C" boundary.
// Database errors are recorded by the adapter; this layer only records errors
// it detects itself.

#include "nanodbc_c.h"
#include "nodbc_c_adapter.h"

#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>

using nodbc_c_adapter::ConnectionAdapter;
using nodbc_c_adapter::ResultAdapter;
using nodbc_c_adapter::StatementAdapter;
using nodbc_c_adapter::Status;
using nodbc_c_adapter::StatusCode;
using nodbc_c_adapter::TransactionAdapter;

struct nODBC_Conn {
    ConnectionAdapter::Ptr impl;
};

struct nODBC_Result {
    std::unique_ptr<ResultAdapter> impl;
};

struct nODBC_Stmt {
    std::unique_ptr<StatementAdapter> impl;
};

struct nODBC_Tx {
    std::unique_ptr<TransactionAdapter> impl;
};

namespace {

nODBC_Status to_c(StatusCode code) noexcept {
    switch (code) {
        case StatusCode::Ok: return NODBC_OK;
        case StatusCode::NoData: return NODBC_NO_DATA;
        case StatusCode::InvalidArg: return NODBC_ERR_INVALID_ARG;
        case StatusCode::DbError: return NODBC_ERR_DB;
        case StatusCode::Truncated: return NODBC_ERR_TRUNCATED;
        case StatusCode::Internal: break;
    }
    return NODBC_ERR_INTERNAL;
}

nODBC_Status to_c(const Status& st) noexcept { return to_c(st.code); }

// Records an error detected by this layer and returns the matching C status.
nODBC_Status fail(ConnectionAdapter* ctx, StatusCode code, const char* msg) noexcept {
    try {
        Status st;
        st.code = code;
        st.message = msg;
        if (ctx != nullptr) {
            ctx->fail(std::move(st));
        } else {
            nodbc_c_adapter::set_thread_error(st.message);
        }
    } catch (...) {
        // Out of memory while recording the message; the status code still stands.
    }
    return to_c(code);
}

nODBC_Status invalid(ConnectionAdapter* ctx, const char* msg) noexcept {
    return fail(ctx, StatusCode::InvalidArg, msg);
}

// Runs fn, converting anything thrown by this layer (e.g. std::bad_alloc while
// copying a C string) into a status code.
template <typename Fn>
nODBC_Status guard(ConnectionAdapter* ctx, Fn&& fn) noexcept {
    try {
        return fn();
    } catch (const std::bad_alloc&) {
        return fail(ctx, StatusCode::Internal, "Out of memory");
    } catch (...) {
        return fail(ctx, StatusCode::Internal, "Unexpected exception in nanodbc_c");
    }
}

ConnectionAdapter* ctx_of(const nODBC_Conn* h) noexcept {
    return h != nullptr ? h->impl.get() : nullptr;
}

template <typename Handle>
ConnectionAdapter* ctx_of(const Handle* h) noexcept {
    return (h != nullptr && h->impl) ? h->impl->owner() : nullptr;
}

// Validates a result/statement/transaction handle and forwards to the adapter.
template <typename Handle, typename Fn>
nODBC_Status with_handle(Handle* h, const char* null_msg, Fn&& fn) noexcept {
    ConnectionAdapter* ctx = ctx_of(h);
    if (h == nullptr || !h->impl) {
        return invalid(ctx, null_msg);
    }
    return guard(ctx, [&] { return to_c(fn(*h->impl)); });
}

std::optional<long> timeout_opt(bool has_timeout, long timeout_sec) noexcept {
    return has_timeout ? std::optional<long>(timeout_sec) : std::nullopt;
}

// Copies `src` into a caller buffer following the "String buffers" contract in
// nanodbc_c.h. On truncation the cut is moved back to a UTF-8 code point boundary.
nODBC_Status write_buf(std::string_view src, char* buf, size_t buf_len, size_t* out_len) noexcept {
    if (out_len != nullptr) {
        *out_len = src.size();
    }
    if (buf == nullptr || buf_len == 0) {
        return src.empty() ? NODBC_OK : NODBC_ERR_TRUNCATED;
    }
    if (src.size() < buf_len) {
        std::memcpy(buf, src.data(), src.size());
        buf[src.size()] = '\0';
        return NODBC_OK;
    }
    size_t n = buf_len - 1;
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) {
        --n; // src[n] continues a multi-byte sequence; don't split it
    }
    std::memcpy(buf, src.data(), n);
    buf[n] = '\0';
    return NODBC_ERR_TRUNCATED;
}

// --- Column addressing: by index or by name ---

struct ByName {
    const char* name;
};

nODBC_Status resolve(nODBC_Result*, short col, short& out_col) noexcept {
    out_col = col;
    return NODBC_OK;
}

nODBC_Status resolve(nODBC_Result* res, ByName key, short& out_col) {
    if (key.name == nullptr) {
        return invalid(res->impl->owner(), "name must not be NULL");
    }
    return to_c(res->impl->resolve_column(key.name, out_col));
}

// Shared body of the typed getters. `Native` is the adapter-side type, `CT` the C
// type; `apply(native, is_null, out)` converts and applies any fallback.
template <typename Native, typename CT, typename Key, typename Apply>
nODBC_Status get_column(
    nODBC_Result* res,
    Key key,
    CT* out_val,
    bool* out_is_null,
    Apply&& apply) noexcept {
    ConnectionAdapter* ctx = ctx_of(res);
    if (out_is_null != nullptr) {
        *out_is_null = false;
    }
    if (out_val == nullptr) {
        return invalid(ctx, "output pointer must not be NULL");
    }
    *out_val = CT{};
    if (res == nullptr || !res->impl) {
        return invalid(ctx, "res must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        short col = 0;
        if (nODBC_Status rc = resolve(res, key, col); rc != NODBC_OK) {
            return rc;
        }
        Native value{};
        bool is_null = false;
        Status st = res->impl->get(col, value, is_null);
        if (!st.ok()) {
            return to_c(st);
        }
        apply(value, is_null, *out_val);
        if (out_is_null != nullptr) {
            *out_is_null = is_null;
        }
        return NODBC_OK;
    });
}

template <typename T, typename Key>
nODBC_Status get_scalar(
    nODBC_Result* res, Key key, bool has_fallback, T fallback, T* out_val, bool* out_is_null) noexcept {
    return get_column<T>(res, key, out_val, out_is_null, [&](T v, bool is_null, T& out) {
        out = (is_null && has_fallback) ? fallback : v;
    });
}

template <typename Key>
nODBC_Status get_date(nODBC_Result* res, Key key, nODBC_Date* out, bool* out_is_null) noexcept {
    return get_column<nanodbc::date>(res, key, out, out_is_null,
        [](const nanodbc::date& d, bool, nODBC_Date& o) {
            o = nODBC_Date{d.year, d.month, d.day};
        });
}

template <typename Key>
nODBC_Status get_timestamp(nODBC_Result* res, Key key, nODBC_Timestamp* out, bool* out_is_null) noexcept {
    return get_column<nanodbc::timestamp>(res, key, out, out_is_null,
        [](const nanodbc::timestamp& t, bool, nODBC_Timestamp& o) {
            o = nODBC_Timestamp{t.year, t.month, t.day, t.hour, t.min, t.sec, t.fract};
        });
}

template <typename Key>
nODBC_Status get_str(
    nODBC_Result* res,
    Key key,
    bool has_fallback,
    const char* fallback,
    char* buf,
    size_t buf_len,
    size_t* out_len,
    bool* out_is_null) noexcept {
    ConnectionAdapter* ctx = ctx_of(res);
    if (out_len != nullptr) {
        *out_len = 0;
    }
    if (out_is_null != nullptr) {
        *out_is_null = false;
    }
    if (buf != nullptr && buf_len > 0) {
        buf[0] = '\0';
    }
    if (res == nullptr || !res->impl) {
        return invalid(ctx, "res must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        short col = 0;
        if (nODBC_Status rc = resolve(res, key, col); rc != NODBC_OK) {
            return rc;
        }
        std::string_view value;
        bool is_null = false;
        Status st = res->impl->get_str(col, value, is_null);
        if (!st.ok()) {
            return to_c(st);
        }
        if (out_is_null != nullptr) {
            *out_is_null = is_null;
        }
        if (is_null && has_fallback && fallback != nullptr) {
            value = fallback;
        }
        return write_buf(value, buf, buf_len, out_len);
    });
}

} // namespace

extern "C" {

// --- Errors ---------------------------------------------------------------

const char* nODBC_last_error(const nODBC_Conn* conn) {
    if (conn != nullptr && conn->impl) {
        return conn->impl->last_error().c_str();
    }
    return nodbc_c_adapter::thread_error().c_str();
}

const char* nODBC_status_str(nODBC_Status status) {
    switch (status) {
        case NODBC_OK: return "NODBC_OK";
        case NODBC_NO_DATA: return "NODBC_NO_DATA";
        case NODBC_ERR_INVALID_ARG: return "NODBC_ERR_INVALID_ARG";
        case NODBC_ERR_DB: return "NODBC_ERR_DB";
        case NODBC_ERR_TRUNCATED: return "NODBC_ERR_TRUNCATED";
        case NODBC_ERR_INTERNAL: return "NODBC_ERR_INTERNAL";
    }
    return "NODBC_UNKNOWN_STATUS";
}

// --- Connections ----------------------------------------------------------

nODBC_Status nODBC_connect(
    const char* conn_str,
    bool has_timeout,
    long timeout_sec,
    nODBC_Conn** out_conn) {
    if (out_conn == nullptr) {
        return invalid(nullptr, "out_conn must not be NULL");
    }
    *out_conn = nullptr;
    if (conn_str == nullptr) {
        return invalid(nullptr, "conn_str must not be NULL");
    }
    return guard(nullptr, [&]() -> nODBC_Status {
        ConnectionAdapter::Ptr conn;
        Status st = ConnectionAdapter::connect_str(conn_str, timeout_opt(has_timeout, timeout_sec), conn);
        if (!st.ok()) {
            return to_c(st);
        }
        *out_conn = new nODBC_Conn{std::move(conn)};
        return NODBC_OK;
    });
}

nODBC_Status nODBC_connect_dsn(
    const char* dsn,
    const char* user,
    const char* pass,
    bool has_timeout,
    long timeout_sec,
    nODBC_Conn** out_conn) {
    if (out_conn == nullptr) {
        return invalid(nullptr, "out_conn must not be NULL");
    }
    *out_conn = nullptr;
    if (dsn == nullptr) {
        return invalid(nullptr, "dsn must not be NULL");
    }
    return guard(nullptr, [&]() -> nODBC_Status {
        ConnectionAdapter::Ptr conn;
        Status st = ConnectionAdapter::connect_dsn(
            dsn, user ? user : "", pass ? pass : "", timeout_opt(has_timeout, timeout_sec), conn);
        if (!st.ok()) {
            return to_c(st);
        }
        *out_conn = new nODBC_Conn{std::move(conn)};
        return NODBC_OK;
    });
}

nODBC_Status nODBC_disconnect(nODBC_Conn* conn) {
    delete conn;
    return NODBC_OK;
}

nODBC_Status nODBC_driver_name(nODBC_Conn* conn, char* buf, size_t buf_len, size_t* out_len) {
    if (out_len != nullptr) {
        *out_len = 0;
    }
    ConnectionAdapter* ctx = ctx_of(conn);
    if (ctx == nullptr) {
        return invalid(nullptr, "conn must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        std::string name;
        Status st = ctx->driver_name_utf8(name);
        return st.ok() ? write_buf(name, buf, buf_len, out_len) : to_c(st);
    });
}

nODBC_Status nODBC_exec(nODBC_Conn* conn, const char* sql, nODBC_Result** out_res) {
    if (out_res != nullptr) {
        *out_res = nullptr;
    }
    ConnectionAdapter* ctx = ctx_of(conn);
    if (ctx == nullptr) {
        return invalid(nullptr, "conn must not be NULL");
    }
    if (sql == nullptr) {
        return invalid(ctx, "sql must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        std::unique_ptr<ResultAdapter> res;
        Status st = ctx->exec_direct(conn->impl, sql, res);
        if (!st.ok()) {
            return to_c(st);
        }
        if (res && out_res != nullptr) {
            *out_res = new nODBC_Result{std::move(res)};
        }
        return NODBC_OK;
    });
}

// --- Result sets ----------------------------------------------------------

void nODBC_res_free(nODBC_Result* res) {
    delete res;
}

nODBC_Status nODBC_res_next(nODBC_Result* res, bool* out_has_row) {
    if (out_has_row == nullptr) {
        return invalid(ctx_of(res), "out_has_row must not be NULL");
    }
    *out_has_row = false;
    return with_handle(res, "res must not be NULL", [&](ResultAdapter& r) { return r.next(*out_has_row); });
}

nODBC_Status nODBC_res_columns(const nODBC_Result* res, short* out_cols) {
    if (out_cols == nullptr) {
        return invalid(ctx_of(res), "out_cols must not be NULL");
    }
    *out_cols = 0;
    return with_handle(res, "res must not be NULL", [&](const ResultAdapter& r) { return r.columns(*out_cols); });
}

nODBC_Status nODBC_res_affected_rows(const nODBC_Result* res, long* out_rows) {
    if (out_rows == nullptr) {
        return invalid(ctx_of(res), "out_rows must not be NULL");
    }
    *out_rows = 0;
    return with_handle(res, "res must not be NULL", [&](const ResultAdapter& r) { return r.affected_rows(*out_rows); });
}

nODBC_Status nODBC_res_rowset_size(const nODBC_Result* res, unsigned long* out_size) {
    if (out_size == nullptr) {
        return invalid(ctx_of(res), "out_size must not be NULL");
    }
    *out_size = 0;
    return with_handle(res, "res must not be NULL", [&](const ResultAdapter& r) { return r.rowset_size(*out_size); });
}

nODBC_Status nODBC_res_column_name(nODBC_Result* res, short col, char* buf, size_t buf_len, size_t* out_len) {
    if (out_len != nullptr) {
        *out_len = 0;
    }
    ConnectionAdapter* ctx = ctx_of(res);
    if (res == nullptr || !res->impl) {
        return invalid(ctx, "res must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        std::string name;
        Status st = res->impl->column_name_utf8(col, name);
        return st.ok() ? write_buf(name, buf, buf_len, out_len) : to_c(st);
    });
}

// --- Column getters -------------------------------------------------------

nODBC_Status nODBC_get_int_idx(nODBC_Result* res, short col, bool has_fallback, int32_t fallback,
                               int32_t* out_val, bool* out_is_null) {
    return get_scalar(res, col, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_int_name(nODBC_Result* res, const char* name, bool has_fallback, int32_t fallback,
                                int32_t* out_val, bool* out_is_null) {
    return get_scalar(res, ByName{name}, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_i64_idx(nODBC_Result* res, short col, bool has_fallback, int64_t fallback,
                               int64_t* out_val, bool* out_is_null) {
    return get_scalar(res, col, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_i64_name(nODBC_Result* res, const char* name, bool has_fallback, int64_t fallback,
                                int64_t* out_val, bool* out_is_null) {
    return get_scalar(res, ByName{name}, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_double_idx(nODBC_Result* res, short col, bool has_fallback, double fallback,
                                  double* out_val, bool* out_is_null) {
    return get_scalar(res, col, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_double_name(nODBC_Result* res, const char* name, bool has_fallback, double fallback,
                                   double* out_val, bool* out_is_null) {
    return get_scalar(res, ByName{name}, has_fallback, fallback, out_val, out_is_null);
}

nODBC_Status nODBC_get_str_idx(nODBC_Result* res, short col, bool has_fallback, const char* fallback,
                               char* buf, size_t buf_len, size_t* out_len, bool* out_is_null) {
    return get_str(res, col, has_fallback, fallback, buf, buf_len, out_len, out_is_null);
}

nODBC_Status nODBC_get_str_name(nODBC_Result* res, const char* name, bool has_fallback, const char* fallback,
                                char* buf, size_t buf_len, size_t* out_len, bool* out_is_null) {
    return get_str(res, ByName{name}, has_fallback, fallback, buf, buf_len, out_len, out_is_null);
}

nODBC_Status nODBC_get_date_idx(nODBC_Result* res, short col, nODBC_Date* out_date, bool* out_is_null) {
    return get_date(res, col, out_date, out_is_null);
}

nODBC_Status nODBC_get_date_name(nODBC_Result* res, const char* name, nODBC_Date* out_date, bool* out_is_null) {
    return get_date(res, ByName{name}, out_date, out_is_null);
}

nODBC_Status nODBC_get_timestamp_idx(nODBC_Result* res, short col, nODBC_Timestamp* out_ts, bool* out_is_null) {
    return get_timestamp(res, col, out_ts, out_is_null);
}

nODBC_Status nODBC_get_timestamp_name(nODBC_Result* res, const char* name, nODBC_Timestamp* out_ts,
                                      bool* out_is_null) {
    return get_timestamp(res, ByName{name}, out_ts, out_is_null);
}

// --- Prepared statements --------------------------------------------------

nODBC_Status nODBC_stmt_new(nODBC_Conn* conn, nODBC_Stmt** out_stmt) {
    ConnectionAdapter* ctx = ctx_of(conn);
    if (out_stmt == nullptr) {
        return invalid(ctx, "out_stmt must not be NULL");
    }
    *out_stmt = nullptr;
    if (ctx == nullptr) {
        return invalid(nullptr, "conn must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        *out_stmt = new nODBC_Stmt{std::make_unique<StatementAdapter>(conn->impl)};
        return NODBC_OK;
    });
}

void nODBC_stmt_free(nODBC_Stmt* stmt) {
    delete stmt;
}

nODBC_Status nODBC_stmt_prepare(nODBC_Stmt* stmt, const char* sql) {
    if (sql == nullptr) {
        return invalid(ctx_of(stmt), "sql must not be NULL");
    }
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.prepare(sql); });
}

nODBC_Status nODBC_stmt_exec(nODBC_Stmt* stmt, size_t exec_count, nODBC_Result** out_res) {
    if (out_res != nullptr) {
        *out_res = nullptr;
    }
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        std::unique_ptr<ResultAdapter> res;
        Status st = s.execute(exec_count, res);
        if (st.ok() && res && out_res != nullptr) {
            *out_res = new nODBC_Result{std::move(res)};
        }
        return st;
    });
}

nODBC_Status nODBC_stmt_transact(nODBC_Stmt* stmt, size_t elements) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.transact(elements); });
}

nODBC_Status nODBC_bind_int(nODBC_Stmt* stmt, short param_idx, int32_t val) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.bind_int(param_idx, val); });
}

nODBC_Status nODBC_bind_i64(nODBC_Stmt* stmt, short param_idx, int64_t val) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.bind_i64(param_idx, val); });
}

nODBC_Status nODBC_bind_double(nODBC_Stmt* stmt, short param_idx, double val) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.bind_double(param_idx, val); });
}

nODBC_Status nODBC_bind_str(nODBC_Stmt* stmt, short param_idx, const char* val) {
    if (val == nullptr) {
        return invalid(ctx_of(stmt), "val must not be NULL");
    }
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.bind_str(param_idx, val); });
}

nODBC_Status nODBC_bind_null(nODBC_Stmt* stmt, short param_idx, size_t count) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) { return s.bind_null(param_idx, count); });
}

nODBC_Status nODBC_bind_int_batch(nODBC_Stmt* stmt, short param_idx, const int32_t* values, size_t count,
                                  const bool* null_flags, const int32_t* null_sentinel) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        return s.bind_int_batch(param_idx, values, count, null_flags, null_sentinel);
    });
}

nODBC_Status nODBC_bind_i64_batch(nODBC_Stmt* stmt, short param_idx, const int64_t* values, size_t count,
                                  const bool* null_flags, const int64_t* null_sentinel) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        return s.bind_i64_batch(param_idx, values, count, null_flags, null_sentinel);
    });
}

nODBC_Status nODBC_bind_float_batch(nODBC_Stmt* stmt, short param_idx, const float* values, size_t count,
                                    const bool* null_flags) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        return s.bind_float_batch(param_idx, values, count, null_flags);
    });
}

nODBC_Status nODBC_bind_double_batch(nODBC_Stmt* stmt, short param_idx, const double* values, size_t count,
                                     const bool* null_flags, const double* null_sentinel) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        return s.bind_double_batch(param_idx, values, count, null_flags, null_sentinel);
    });
}

nODBC_Status nODBC_bind_str_rows(nODBC_Stmt* stmt, short param_idx, const void* rows_base, size_t count,
                                 size_t row_stride_bytes, const bool* null_flags, const char* null_sentinel) {
    return with_handle(stmt, "stmt must not be NULL", [&](StatementAdapter& s) {
        return s.bind_str_rows(param_idx, rows_base, count, row_stride_bytes, null_flags, null_sentinel);
    });
}

// --- Transactions ---------------------------------------------------------

nODBC_Status nODBC_tx_begin(nODBC_Conn* conn, nODBC_Tx** out_tx) {
    ConnectionAdapter* ctx = ctx_of(conn);
    if (out_tx == nullptr) {
        return invalid(ctx, "out_tx must not be NULL");
    }
    *out_tx = nullptr;
    if (ctx == nullptr) {
        return invalid(nullptr, "conn must not be NULL");
    }
    return guard(ctx, [&]() -> nODBC_Status {
        std::unique_ptr<TransactionAdapter> tx;
        Status st = TransactionAdapter::begin(conn->impl, tx);
        if (!st.ok()) {
            return to_c(st);
        }
        *out_tx = new nODBC_Tx{std::move(tx)};
        return NODBC_OK;
    });
}

nODBC_Status nODBC_tx_commit(nODBC_Tx* tx) {
    return with_handle(tx, "tx must not be NULL", [](TransactionAdapter& t) { return t.commit(); });
}

nODBC_Status nODBC_tx_rollback(nODBC_Tx* tx) {
    return with_handle(tx, "tx must not be NULL", [](TransactionAdapter& t) { return t.rollback(); });
}

void nODBC_tx_free(nODBC_Tx* tx) {
    delete tx;
}

} // extern "C"
