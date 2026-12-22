# Changelog

## 1.0.0

First tagged release.

### Fixed
- `nODBC_disconnect()` now frees the connection handle. Previously every connection leaked its handle.
- Rebinding a parameter on a prepared statement replaces its buffer instead of keeping every previous one, so memory no longer grows with each bind in a loop.
- String truncation no longer splits a multi-byte UTF-8 sequence.
- Exceptions raised in the C layer itself (for example `std::bad_alloc` while copying an argument) no longer escape through `extern "C"` functions.
- Invalid UTF-8 input and unpaired UTF-16 surrogates are replaced with U+FFFD instead of producing malformed output (only relevant when nanodbc is built with `NANODBC_ENABLE_UNICODE`).
- `nODBC_stmt_exec` and `nODBC_stmt_transact` reject counts that overflow `long`. `nODBC_bind_str_rows` rejects `count * stride` overflow.

### Changed
- Unknown column names, out-of-range indices, and type-incompatible reads now return `NODBC_ERR_INVALID_ARG` instead of `NODBC_ERR_INTERNAL`.
- `nODBC_driver_name()` on a closed connection returns an error instead of an empty string.
- Every error is also recorded per thread, so `nODBC_last_error(NULL)` always reports the most recent error on the calling thread.
- nanodbc and ODBC are now private link dependencies. The public header never exposed them.
- The build defaults to `Release` when no build type is given.

### Added
- `nODBC_get_date_name()`, for parity with the other typed getters.
- `nODBC_status_str()`.
- Version macros `NANODBC_C_VERSION_MAJOR`, `NANODBC_C_VERSION_MINOR`, and `NANODBC_C_VERSION_PATCH`. Shared-library `SOVERSION`.
- Install rules and a CMake package (`find_package(nanodbc_c)` → `nanodbc_c::nanodbc_c`).
- `examples/quickstart.c`, which is built and run by CTest.
- The test binary reads the connection string from the environment and reports *skipped* (exit 77) when none is set. This replaces a POSIX-shell wrapper in CMake.
- GitHub Actions CI covering GCC and Clang, static and shared builds, and ASan/UBSan.

### Performance
- Reading a column by name resolves it once per result set, then uses a cached index.
- Re-reading the same string cell (the truncation-retry pattern) is served from a cache instead of querying the driver again.
- Each getter makes one nanodbc call (`get_ref` into `std::optional`) instead of `is_null` followed by `get`.
