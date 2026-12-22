#include "nodbc_c_adapter.h"

#include <climits>
#include <cstdint>
#include <cstring>
#include <exception>
#include <new>
#include <type_traits>
#include <utility>

namespace nodbc_c_adapter {
namespace {

// ---------------------------------------------------------------------------
// UTF-8 <-> nanodbc::string
//
// nanodbc::string is std::string by default, or a UTF-16 (char16_t / wchar_t)
// string when nanodbc is built with NANODBC_ENABLE_UNICODE. Narrow strings are
// passed through unchanged; wide strings are transcoded, with malformed input
// (bad UTF-8, unpaired surrogates) replaced by U+FFFD.
// ---------------------------------------------------------------------------

constexpr std::uint32_t kReplacement = 0xFFFD;

constexpr bool is_surrogate(std::uint32_t cp) noexcept { return cp >= 0xD800 && cp <= 0xDFFF; }

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp > 0x10FFFF || is_surrogate(cp)) {
        cp = kReplacement;
    }
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// Decodes one code point starting at s[i] and advances i. Invalid sequences
// (overlong, surrogate, out of range, truncated) yield U+FFFD and consume only
// the bytes that were part of the bad sequence.
std::uint32_t decode_utf8(std::string_view s, std::size_t& i) noexcept {
    const auto b0 = static_cast<unsigned char>(s[i++]);
    if (b0 < 0x80) {
        return b0;
    }
    std::size_t extra;
    std::uint32_t cp;
    std::uint32_t min_cp;
    if ((b0 & 0xE0) == 0xC0) {
        extra = 1, cp = b0 & 0x1F, min_cp = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
        extra = 2, cp = b0 & 0x0F, min_cp = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
        extra = 3, cp = b0 & 0x07, min_cp = 0x10000;
    } else {
        return kReplacement;
    }
    for (std::size_t k = 0; k < extra; ++k) {
        if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            return kReplacement;
        }
        cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    if (cp < min_cp || cp > 0x10FFFF || is_surrogate(cp)) {
        return kReplacement;
    }
    return cp;
}

using NativeChar = nanodbc::string::value_type;
constexpr bool kNarrowNative = std::is_same_v<nanodbc::string, std::string>;

template <typename S>
std::string to_utf8(S&& src) {
    if constexpr (kNarrowNative) {
        return std::forward<S>(src);
    } else {
        using U = std::make_unsigned_t<NativeChar>;
        std::string out;
        out.reserve(src.size());
        for (std::size_t i = 0; i < src.size();) {
            std::uint32_t cp = static_cast<U>(src[i++]);
            if constexpr (sizeof(NativeChar) == 2) {
                if (cp >= 0xD800 && cp <= 0xDBFF && i < src.size()) {
                    const std::uint32_t lo = static_cast<U>(src[i]);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        ++i;
                    }
                }
            }
            append_utf8(out, cp);
        }
        return out;
    }
}

nanodbc::string from_utf8(std::string_view utf8) {
    if constexpr (kNarrowNative) {
        return nanodbc::string(utf8);
    } else {
        nanodbc::string out;
        out.reserve(utf8.size());
        for (std::size_t i = 0; i < utf8.size();) {
            std::uint32_t cp = decode_utf8(utf8, i);
            if constexpr (sizeof(NativeChar) == 2) {
                if (cp >= 0x10000) {
                    cp -= 0x10000;
                    out.push_back(static_cast<NativeChar>(0xD800 | (cp >> 10)));
                    out.push_back(static_cast<NativeChar>(0xDC00 | (cp & 0x3FF)));
                    continue;
                }
            }
            out.push_back(static_cast<NativeChar>(cp));
        }
        return out;
    }
}

// ---------------------------------------------------------------------------
// Error handling
// ---------------------------------------------------------------------------

thread_local std::string t_last_error;

Status record(ConnectionAdapter* conn, Status st) noexcept {
    if (conn != nullptr) {
        return conn->fail(std::move(st));
    }
    if (!st.message.empty()) {
        set_thread_error(st.message);
    }
    return st;
}

// Runs fn, translating any exception into a Status. Failures (including
// non-exception failures returned by fn) are recorded on `conn`.
template <typename Fn>
Status guarded(ConnectionAdapter* conn, Fn&& fn) noexcept {
    Status st;
    try {
        st = fn();
    } catch (const nanodbc::index_range_error& e) {
        st = Status::invalid_arg(e.what());
    } catch (const nanodbc::type_incompatible_error& e) {
        st = Status::invalid_arg(e.what());
    } catch (const nanodbc::database_error& e) {
        st = Status::db_error(e.what());
    } catch (const std::bad_alloc&) {
        st = Status::internal("Out of memory");
    } catch (const std::exception& e) {
        st = Status::internal(e.what());
    } catch (...) {
        st = Status::internal("Unknown exception in nanodbc adapter");
    }
    if (!st.ok()) {
        return record(conn, std::move(st));
    }
    return st;
}

// Converts a size_t count to the `long` nanodbc expects, rejecting overflow.
bool to_long(std::size_t n, long& out) noexcept {
    if (n == 0 || n > static_cast<std::size_t>(LONG_MAX)) {
        return false;
    }
    out = static_cast<long>(n);
    return true;
}

// ---------------------------------------------------------------------------
// Staged binding storage
// ---------------------------------------------------------------------------

template <typename T>
struct ValueBuffer final : StatementAdapter::StagedBinding {
    std::vector<T> values;
    std::unique_ptr<bool[]> nulls;
};

struct StringBuffer final : StatementAdapter::StagedBinding {
    explicit StringBuffer(nanodbc::string v) : value(std::move(v)) {}
    nanodbc::string value;
};

struct StringRowsBuffer final : StatementAdapter::StagedBinding {
    std::vector<nanodbc::string> values;
    std::unique_ptr<bool[]> nulls;
};

} // namespace

void set_thread_error(const std::string& msg) noexcept {
    try {
        t_last_error = msg;
    } catch (...) {
        t_last_error.clear();
    }
}

const std::string& thread_error() noexcept { return t_last_error; }

// ---------------------------------------------------------------------------
// ConnectionAdapter
// ---------------------------------------------------------------------------

Status ConnectionAdapter::fail(Status st) noexcept {
    if (!st.message.empty()) {
        try {
            last_error_ = st.message;
        } catch (...) {
            last_error_.clear();
        }
        set_thread_error(st.message);
    }
    return st;
}

bool ConnectionAdapter::connected() const noexcept {
    try {
        return conn_.connected();
    } catch (...) {
        return false;
    }
}

Status ConnectionAdapter::connect_str(
    const std::string& utf8_conn_str,
    std::optional<long> timeout_sec,
    Ptr& out_conn) noexcept {
    out_conn.reset();
    return guarded(nullptr, [&]() -> Status {
        if (utf8_conn_str.empty()) {
            return Status::invalid_arg("Connection string must not be empty");
        }
        nanodbc::connection conn(from_utf8(utf8_conn_str), timeout_sec.value_or(0));
        out_conn = std::make_shared<ConnectionAdapter>(std::move(conn));
        return Status::success();
    });
}

Status ConnectionAdapter::connect_dsn(
    const std::string& utf8_dsn,
    const std::string& utf8_user,
    const std::string& utf8_pass,
    std::optional<long> timeout_sec,
    Ptr& out_conn) noexcept {
    out_conn.reset();
    return guarded(nullptr, [&]() -> Status {
        if (utf8_dsn.empty()) {
            return Status::invalid_arg("DSN must not be empty");
        }
        nanodbc::connection conn(
            from_utf8(utf8_dsn), from_utf8(utf8_user), from_utf8(utf8_pass), timeout_sec.value_or(0));
        out_conn = std::make_shared<ConnectionAdapter>(std::move(conn));
        return Status::success();
    });
}

Status ConnectionAdapter::driver_name_utf8(std::string& out_name) noexcept {
    out_name.clear();
    return guarded(this, [&]() -> Status {
        if (!conn_.connected()) {
            return Status::invalid_arg("Connection is not active");
        }
        out_name = to_utf8(conn_.driver_name());
        return Status::success();
    });
}

Status ConnectionAdapter::exec_direct(
    const Ptr& self,
    const std::string& utf8_sql,
    std::unique_ptr<ResultAdapter>& out_result) noexcept {
    out_result.reset();
    return guarded(this, [&]() -> Status {
        if (!conn_.connected()) {
            return Status::invalid_arg("Connection is not active");
        }
        if (utf8_sql.empty()) {
            return Status::invalid_arg("SQL statement must not be empty");
        }
        nanodbc::result res = nanodbc::execute(conn_, from_utf8(utf8_sql));
        if (res.columns() > 0) {
            out_result = std::make_unique<ResultAdapter>(self, std::move(res));
        }
        return Status::success();
    });
}

// ---------------------------------------------------------------------------
// ResultAdapter
// ---------------------------------------------------------------------------

ResultAdapter::ResultAdapter(ConnectionAdapter::Ptr owner, nanodbc::result res) noexcept
    : owner_(std::move(owner)), res_(std::move(res)) {}

Status ResultAdapter::next(bool& out_has_row) noexcept {
    out_has_row = false;
    str_cache_col_ = -1;
    return guarded(owner_.get(), [&]() -> Status {
        out_has_row = res_.next();
        return out_has_row ? Status::success() : Status::no_data();
    });
}

Status ResultAdapter::columns(short& out_cols) const noexcept {
    out_cols = 0;
    return guarded(owner_.get(), [&]() -> Status {
        out_cols = res_.columns();
        return Status::success();
    });
}

Status ResultAdapter::affected_rows(long& out_rows) const noexcept {
    out_rows = 0;
    return guarded(owner_.get(), [&]() -> Status {
        out_rows = res_.affected_rows();
        return Status::success();
    });
}

Status ResultAdapter::rowset_size(unsigned long& out_size) const noexcept {
    out_size = 0;
    return guarded(owner_.get(), [&]() -> Status {
        out_size = res_.rowset_size();
        return Status::success();
    });
}

Status ResultAdapter::check_col(short col) noexcept {
    return col < 0 ? Status::invalid_arg("Column index must be non-negative") : Status::success();
}

Status ResultAdapter::column_name_utf8(short col, std::string& out_name) noexcept {
    out_name.clear();
    return guarded(owner_.get(), [&]() -> Status {
        if (Status st = check_col(col); !st.ok()) {
            return st;
        }
        out_name = to_utf8(res_.column_name(col));
        return Status::success();
    });
}

Status ResultAdapter::resolve_column(const std::string& utf8_name, short& out_col) noexcept {
    out_col = -1;
    return guarded(owner_.get(), [&]() -> Status {
        if (utf8_name.empty()) {
            return Status::invalid_arg("Column name must not be empty");
        }
        if (auto it = name_cache_.find(utf8_name); it != name_cache_.end()) {
            out_col = it->second;
            return Status::success();
        }
        const short col = res_.column(from_utf8(utf8_name));
        name_cache_.emplace(utf8_name, col);
        out_col = col;
        return Status::success();
    });
}

// Uses nanodbc's std::optional overload of get_ref(): it checks the NULL
// indicator, reads, and re-checks after the read (an unbound column's NULL-ness
// is only known once SQLGetData has run), reporting NULL as an empty optional.
// That gives value and NULL-ness in one call with no exception on NULL.
template <typename T>
Status ResultAdapter::get_value(short col, T& out, bool& out_is_null) noexcept {
    out = T{};
    out_is_null = false;
    return guarded(owner_.get(), [&]() -> Status {
        if (Status st = check_col(col); !st.ok()) {
            return st;
        }
        std::optional<T> value;
        res_.get_ref(col, value);
        out_is_null = !value.has_value();
        if (value) {
            out = *value;
        }
        return Status::success();
    });
}

Status ResultAdapter::get(short col, std::int32_t& out, bool& is_null) noexcept { return get_value(col, out, is_null); }
Status ResultAdapter::get(short col, std::int64_t& out, bool& is_null) noexcept { return get_value(col, out, is_null); }
Status ResultAdapter::get(short col, double& out, bool& is_null) noexcept { return get_value(col, out, is_null); }
Status ResultAdapter::get(short col, nanodbc::date& out, bool& is_null) noexcept { return get_value(col, out, is_null); }
Status ResultAdapter::get(short col, nanodbc::timestamp& out, bool& is_null) noexcept { return get_value(col, out, is_null); }

Status ResultAdapter::get_str(short col, std::string_view& out, bool& out_is_null) noexcept {
    out = {};
    out_is_null = false;
    return guarded(owner_.get(), [&]() -> Status {
        if (Status st = check_col(col); !st.ok()) {
            return st;
        }
        if (col != str_cache_col_) {
            str_cache_col_ = -1; // stays invalid if the read below throws
            std::optional<nanodbc::string> value;
            res_.get_ref(col, value);
            str_cache_null_ = !value.has_value();
            if (value) {
                str_cache_ = to_utf8(std::move(*value));
            } else {
                str_cache_.clear();
            }
            str_cache_col_ = col;
        }
        out_is_null = str_cache_null_;
        out = str_cache_;
        return Status::success();
    });
}

// ---------------------------------------------------------------------------
// StatementAdapter
// ---------------------------------------------------------------------------

StatementAdapter::StatementAdapter(ConnectionAdapter::Ptr owner) noexcept
    : owner_(std::move(owner)) {}

Status StatementAdapter::check_param(short param_idx) noexcept {
    return param_idx < 0 ? Status::invalid_arg("Parameter index must be non-negative")
                         : Status::success();
}

// Returns the storage slot for a parameter, growing the table if needed. Callers
// fetch the slot *before* binding, so that after a successful bind the only
// remaining step (moving the holder in) cannot throw and leave nanodbc pointing at
// freed memory.
std::unique_ptr<StatementAdapter::StagedBinding>& StatementAdapter::slot(short param_idx) {
    const auto idx = static_cast<std::size_t>(param_idx);
    if (idx >= staged_.size()) {
        staged_.resize(idx + 1);
    }
    return staged_[idx];
}

Status StatementAdapter::prepare(const std::string& utf8_sql) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (!owner_->connected()) {
            return Status::invalid_arg("Connection is not active");
        }
        if (utf8_sql.empty()) {
            return Status::invalid_arg("Prepared SQL must not be empty");
        }
        staged_.clear();
        stmt_.prepare(owner_->raw(), from_utf8(utf8_sql));
        return Status::success();
    });
}

template <typename T>
Status StatementAdapter::bind_one(short param_idx, T value) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (Status st = check_param(param_idx); !st.ok()) {
            return st;
        }
        auto& dst = slot(param_idx);
        auto holder = std::make_unique<ValueBuffer<T>>();
        holder->values.assign(1, value);
        stmt_.bind(param_idx, holder->values.data());
        dst = std::move(holder);
        return Status::success();
    });
}

Status StatementAdapter::bind_int(short idx, std::int32_t v) noexcept { return bind_one(idx, v); }
Status StatementAdapter::bind_i64(short idx, std::int64_t v) noexcept { return bind_one(idx, v); }
Status StatementAdapter::bind_double(short idx, double v) noexcept { return bind_one(idx, v); }

Status StatementAdapter::bind_str(short param_idx, std::string_view utf8_value) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (Status st = check_param(param_idx); !st.ok()) {
            return st;
        }
        auto& dst = slot(param_idx);
        auto holder = std::make_unique<StringBuffer>(from_utf8(utf8_value));
        stmt_.bind(param_idx, holder->value.c_str());
        dst = std::move(holder);
        return Status::success();
    });
}

Status StatementAdapter::bind_null(short param_idx, std::size_t count) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (param_idx < 0 || count == 0) {
            return Status::invalid_arg("Invalid parameter index or null count");
        }
        stmt_.bind_null(param_idx, count);
        if (static_cast<std::size_t>(param_idx) < staged_.size()) {
            staged_[static_cast<std::size_t>(param_idx)].reset();
        }
        return Status::success();
    });
}

template <typename T>
Status StatementAdapter::bind_batch(
    short param_idx,
    const T* values,
    std::size_t count,
    const bool* null_flags,
    const T* null_sentinel,
    const char* what) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (param_idx < 0 || count == 0 || values == nullptr) {
            return Status::invalid_arg(std::string("Invalid arguments for ") + what + " batch binding");
        }
        auto& dst = slot(param_idx);
        auto holder = std::make_unique<ValueBuffer<T>>();
        holder->values.assign(values, values + count);

        // A sentinel is folded into explicit flags, giving one code path into nanodbc.
        if (null_flags != nullptr || null_sentinel != nullptr) {
            holder->nulls = std::make_unique<bool[]>(count);
            for (std::size_t i = 0; i < count; ++i) {
                holder->nulls[i] = null_flags != nullptr ? null_flags[i] : values[i] == *null_sentinel;
            }
            stmt_.bind(param_idx, holder->values.data(), count, holder->nulls.get());
        } else {
            stmt_.bind(param_idx, holder->values.data(), count);
        }

        dst = std::move(holder);
        return Status::success();
    });
}

Status StatementAdapter::bind_int_batch(short idx, const std::int32_t* v, std::size_t n,
                                        const bool* nulls, const std::int32_t* sentinel) noexcept {
    return bind_batch(idx, v, n, nulls, sentinel, "int");
}

Status StatementAdapter::bind_i64_batch(short idx, const std::int64_t* v, std::size_t n,
                                        const bool* nulls, const std::int64_t* sentinel) noexcept {
    return bind_batch(idx, v, n, nulls, sentinel, "int64");
}

Status StatementAdapter::bind_float_batch(short idx, const float* v, std::size_t n,
                                          const bool* nulls) noexcept {
    return bind_batch<float>(idx, v, n, nulls, nullptr, "float");
}

Status StatementAdapter::bind_double_batch(short idx, const double* v, std::size_t n,
                                           const bool* nulls, const double* sentinel) noexcept {
    return bind_batch(idx, v, n, nulls, sentinel, "double");
}

Status StatementAdapter::bind_str_rows(
    short param_idx,
    const void* rows_base,
    std::size_t count,
    std::size_t row_stride_bytes,
    const bool* null_flags,
    const char* utf8_null_sentinel) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (param_idx < 0 || count == 0 || rows_base == nullptr || row_stride_bytes == 0 ||
            count > SIZE_MAX / row_stride_bytes) {
            return Status::invalid_arg("Invalid arguments for string row batch binding");
        }
        auto& dst = slot(param_idx);
        auto holder = std::make_unique<StringRowsBuffer>();
        holder->values.reserve(count);

        const bool want_nulls = null_flags != nullptr || utf8_null_sentinel != nullptr;
        const std::string_view sentinel =
            utf8_null_sentinel != nullptr ? std::string_view(utf8_null_sentinel) : std::string_view{};
        if (want_nulls) {
            holder->nulls = std::make_unique<bool[]>(count);
        }

        const auto* base = static_cast<const char*>(rows_base);
        for (std::size_t i = 0; i < count; ++i) {
            const char* row = base + i * row_stride_bytes;
            const void* nul = std::memchr(row, '\0', row_stride_bytes);
            const std::size_t len =
                nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) - row) : row_stride_bytes;
            const std::string_view value(row, len);

            if (want_nulls) {
                holder->nulls[i] = (null_flags != nullptr && null_flags[i]) ||
                                   (utf8_null_sentinel != nullptr && value == sentinel);
            }
            holder->values.push_back(from_utf8(value));
        }

        if (want_nulls) {
            stmt_.bind_strings(param_idx, holder->values, holder->nulls.get());
        } else {
            stmt_.bind_strings(param_idx, holder->values);
        }

        dst = std::move(holder);
        return Status::success();
    });
}

Status StatementAdapter::execute(
    std::size_t exec_count,
    std::unique_ptr<ResultAdapter>& out_result) noexcept {
    out_result.reset();
    return guarded(owner_.get(), [&]() -> Status {
        long batch = 0;
        if (!to_long(exec_count, batch)) {
            return Status::invalid_arg("exec_count must be between 1 and LONG_MAX");
        }
        nanodbc::result res = stmt_.execute(batch);
        if (res.columns() > 0) {
            out_result = std::make_unique<ResultAdapter>(owner_, std::move(res));
        }
        return Status::success();
    });
}

Status StatementAdapter::transact(std::size_t elements) noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        long batch = 0;
        if (!to_long(elements, batch)) {
            return Status::invalid_arg("elements must be between 1 and LONG_MAX");
        }
        nanodbc::transact(stmt_, batch);
        return Status::success();
    });
}

// ---------------------------------------------------------------------------
// TransactionAdapter
// ---------------------------------------------------------------------------

Status TransactionAdapter::begin(
    const ConnectionAdapter::Ptr& owner,
    std::unique_ptr<TransactionAdapter>& out) noexcept {
    out.reset();
    return guarded(owner.get(), [&]() -> Status {
        if (!owner->connected()) {
            return Status::invalid_arg("Connection is not active");
        }
        nanodbc::transaction tx(owner->raw());
        out.reset(new TransactionAdapter(owner, std::move(tx)));
        return Status::success();
    });
}

Status TransactionAdapter::commit() noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (finished_) {
            return Status::invalid_arg("Transaction already committed or rolled back");
        }
        tx_.commit();
        finished_ = true;
        return Status::success();
    });
}

Status TransactionAdapter::rollback() noexcept {
    return guarded(owner_.get(), [&]() -> Status {
        if (finished_) {
            return Status::invalid_arg("Transaction already committed or rolled back");
        }
        tx_.rollback();
        finished_ = true;
        return Status::success();
    });
}

} // namespace nodbc_c_adapter
