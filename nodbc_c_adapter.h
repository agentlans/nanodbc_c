// Internal C++ adapter between nanodbc and the nanodbc_c C ABI.
//
// Nothing in this header is part of the public interface. Every member function is
// noexcept: nanodbc exceptions are caught here and turned into a Status, and the
// message is recorded on the owning connection (see ConnectionAdapter::last_error).
//
// All text crossing this layer is UTF-8; conversion to and from nanodbc::string
// (which may be a UTF-16 / wide string when nanodbc is built with
// NANODBC_ENABLE_UNICODE) happens inside the adapter.

#pragma once

#include <nanodbc/nanodbc.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nodbc_c_adapter {

enum class StatusCode {
    Ok = 0,
    NoData = 1,
    InvalidArg = -1,
    DbError = -2,
    Truncated = -3,
    Internal = -4
};

struct Status {
    StatusCode code = StatusCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == StatusCode::Ok || code == StatusCode::NoData; }

    static Status success() noexcept { return {}; }
    static Status no_data() noexcept { return {StatusCode::NoData, {}}; }
    static Status invalid_arg(std::string msg) noexcept { return make(StatusCode::InvalidArg, std::move(msg)); }
    static Status db_error(std::string msg) noexcept { return make(StatusCode::DbError, std::move(msg)); }
    static Status internal(std::string msg) noexcept { return make(StatusCode::Internal, std::move(msg)); }

private:
    static Status make(StatusCode c, std::string&& msg) noexcept {
        Status st;
        st.code = c;
        st.message = std::move(msg); // move assignment of std::string is noexcept
        return st;
    }
};

/// Records an error message for the calling thread. Used for failures that have
/// no connection to attach to (e.g. a failed connect) and mirrored for all others,
/// so that nODBC_last_error(NULL) always reports the most recent error on the thread.
void set_thread_error(const std::string& msg) noexcept;
const std::string& thread_error() noexcept;

class ResultAdapter;

class ConnectionAdapter {
public:
    using Ptr = std::shared_ptr<ConnectionAdapter>;

    static Status connect_str(
        const std::string& utf8_conn_str,
        std::optional<long> timeout_sec,
        Ptr& out_conn) noexcept;

    static Status connect_dsn(
        const std::string& utf8_dsn,
        const std::string& utf8_user,
        const std::string& utf8_pass,
        std::optional<long> timeout_sec,
        Ptr& out_conn) noexcept;

    Status driver_name_utf8(std::string& out_name) noexcept;
    Status exec_direct(const Ptr& self, const std::string& utf8_sql, std::unique_ptr<ResultAdapter>& out_result) noexcept;

    /// Records `st.message` (if any) as this connection's and this thread's last error,
    /// and returns `st` unchanged so callers can write `return fail(...)`.
    Status fail(Status st) noexcept;

    const std::string& last_error() const noexcept { return last_error_; }
    bool connected() const noexcept;
    nanodbc::connection& raw() noexcept { return conn_; }

    explicit ConnectionAdapter(nanodbc::connection conn) noexcept : conn_(std::move(conn)) {}

private:
    nanodbc::connection conn_;
    std::string last_error_;
};

class ResultAdapter {
public:
    ResultAdapter(ConnectionAdapter::Ptr owner, nanodbc::result res) noexcept;

    ResultAdapter(const ResultAdapter&) = delete;
    ResultAdapter& operator=(const ResultAdapter&) = delete;

    ConnectionAdapter* owner() const noexcept { return owner_.get(); }

    Status next(bool& out_has_row) noexcept;
    Status columns(short& out_cols) const noexcept;
    Status affected_rows(long& out_rows) const noexcept;
    Status rowset_size(unsigned long& out_size) const noexcept;
    Status column_name_utf8(short col, std::string& out_name) noexcept;

    /// Resolves a column name to its index. Lookups are cached per result set, so
    /// reading by name inside a row loop costs one hash lookup after the first row.
    Status resolve_column(const std::string& utf8_name, short& out_col) noexcept;

    // Typed getters. On SQL NULL, `out_is_null` is set and `out` is value-initialized;
    // fallbacks are applied by the caller.
    Status get(short col, std::int32_t& out, bool& out_is_null) noexcept;
    Status get(short col, std::int64_t& out, bool& out_is_null) noexcept;
    Status get(short col, double& out, bool& out_is_null) noexcept;
    Status get(short col, nanodbc::date& out, bool& out_is_null) noexcept;
    Status get(short col, nanodbc::timestamp& out, bool& out_is_null) noexcept;

    /// String getter. `out` views a buffer owned by this adapter that stays valid until
    /// the next call to get_str() for a different cell, or next(). Re-reading the same
    /// cell (e.g. to retry after NODBC_ERR_TRUNCATED) is served from that buffer and
    /// does not touch the driver again, which matters for unbound columns that
    /// SQLGetData can only read once.
    Status get_str(short col, std::string_view& out, bool& out_is_null) noexcept;

private:
    template <typename T>
    Status get_value(short col, T& out, bool& out_is_null) noexcept;
    Status check_col(short col) noexcept;

    ConnectionAdapter::Ptr owner_;
    nanodbc::result res_;
    std::unordered_map<std::string, short> name_cache_;

    // Cached string cell (see get_str).
    short str_cache_col_ = -1;
    bool str_cache_null_ = false;
    std::string str_cache_;
};

class StatementAdapter {
public:
    /// Owns memory that nanodbc's pointer-based bind() keeps referencing until execution.
    struct StagedBinding {
        virtual ~StagedBinding() = default;
    };

    explicit StatementAdapter(ConnectionAdapter::Ptr owner) noexcept;

    StatementAdapter(const StatementAdapter&) = delete;
    StatementAdapter& operator=(const StatementAdapter&) = delete;

    ConnectionAdapter* owner() const noexcept { return owner_.get(); }

    Status prepare(const std::string& utf8_sql) noexcept;

    Status bind_int(short param_idx, std::int32_t value) noexcept;
    Status bind_i64(short param_idx, std::int64_t value) noexcept;
    Status bind_double(short param_idx, double value) noexcept;
    Status bind_str(short param_idx, std::string_view utf8_value) noexcept;
    Status bind_null(short param_idx, std::size_t count) noexcept;

    // Batch bindings. Values are copied, so caller buffers may be reused immediately.
    // If both null_flags and null_sentinel are given, null_flags wins.
    Status bind_int_batch(short param_idx, const std::int32_t* values, std::size_t count,
                          const bool* null_flags, const std::int32_t* null_sentinel) noexcept;
    Status bind_i64_batch(short param_idx, const std::int64_t* values, std::size_t count,
                          const bool* null_flags, const std::int64_t* null_sentinel) noexcept;
    Status bind_float_batch(short param_idx, const float* values, std::size_t count,
                            const bool* null_flags) noexcept;
    Status bind_double_batch(short param_idx, const double* values, std::size_t count,
                             const bool* null_flags, const double* null_sentinel) noexcept;

    /// Binds `count` strings laid out as fixed-width rows (e.g. `char rows[N][M]`),
    /// `row_stride_bytes` apart. Each row is read up to its first NUL or the stride.
    Status bind_str_rows(short param_idx, const void* rows_base, std::size_t count,
                         std::size_t row_stride_bytes, const bool* null_flags,
                         const char* utf8_null_sentinel) noexcept;

    Status execute(std::size_t exec_count, std::unique_ptr<ResultAdapter>& out_result) noexcept;
    Status transact(std::size_t elements) noexcept;

private:
    template <typename T>
    Status bind_one(short param_idx, T value) noexcept;
    template <typename T>
    Status bind_batch(short param_idx, const T* values, std::size_t count,
                      const bool* null_flags, const T* null_sentinel, const char* what) noexcept;
    Status check_param(short param_idx) noexcept;
    std::unique_ptr<StagedBinding>& slot(short param_idx);

    ConnectionAdapter::Ptr owner_;
    nanodbc::statement stmt_;
    // Indexed by parameter position; rebinding a parameter replaces (and frees) the
    // previous buffer instead of accumulating one per bind call.
    std::vector<std::unique_ptr<StagedBinding>> staged_;
};

class TransactionAdapter {
public:
    static Status begin(const ConnectionAdapter::Ptr& owner, std::unique_ptr<TransactionAdapter>& out) noexcept;

    TransactionAdapter(const TransactionAdapter&) = delete;
    TransactionAdapter& operator=(const TransactionAdapter&) = delete;

    ConnectionAdapter* owner() const noexcept { return owner_.get(); }

    Status commit() noexcept;
    Status rollback() noexcept;

private:
    TransactionAdapter(ConnectionAdapter::Ptr owner, nanodbc::transaction tx) noexcept
        : owner_(std::move(owner)), tx_(std::move(tx)) {}

    ConnectionAdapter::Ptr owner_;
    nanodbc::transaction tx_;
    bool finished_ = false;
};

} // namespace nodbc_c_adapter
