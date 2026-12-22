# nanodbc_c

A C11 interface to [nanodbc](https://github.com/nanodbc/nanodbc), the C++17 ODBC wrapper.

`nanodbc_c` enables plain C programs—and any language with a C FFI—to query and manage ODBC databases through nanodbc. It provides connections, direct and prepared statement execution, batch parameter binding, typed column getters, and transactions. C++ exceptions never cross the C ABI boundary, and functions report outcomes through status codes.

```c
nODBC_Conn* conn = NULL;
nODBC_Result* res = NULL;
bool has_row = false;
char name[64];

nODBC_connect("Driver=SQLite3;Database=app.db;", false, 0, &conn);
nODBC_exec(conn, "SELECT name FROM people", &res);
while (nODBC_res_next(res, &has_row) == NODBC_OK && has_row) {
    nODBC_get_str_idx(res, 0, false, NULL, name, sizeof name, NULL, NULL);
    puts(name);
}
nODBC_res_free(res);
nODBC_disconnect(conn);
```

See [`examples/quickstart.c`](examples/quickstart.c) for a complete example with error handling. It is built and run as part of the test suite.

## Features

- **Plain C11 API:** All entry points are `nODBC_*` functions operating on opaque handles, making them straightforward to call from C, Rust, Go, Python `ctypes`, and other FFI layers.
- **Exception-free ABI:** Every nanodbc or C++ exception (including out-of-memory errors) is caught and mapped to an `nODBC_Status` code, with error details available via `nODBC_last_error()`.
- **Safe string handling:** String getters report the full string length and truncate cleanly without splitting UTF-8 sequences. A query-size-then-retry flow is backed by an internal cache, so retries work even for long columns that ODBC can only read once.
- **SQL NULL and fallback support:** Getters report SQL `NULL` values and can return a caller-supplied fallback instead of a default value.
- **Batch parameter binding:** Integer, 64-bit integer, `float`, `double`, and fixed-width string arrays can be bound in a single call, with `NULL`s marked by flags or sentinel values. All bound inputs are copied.
- **Cached column name lookup:** Column name lookups are cached per result set, keeping name-based reads fast inside row loops.
- **Transactions:** Supports explicit begin, commit, and rollback, and automatically rolls back uncommitted transactions when freed.
- **Reference-counted handle lifetimes:** Result, statement, and transaction handles retain a reference to their connection, allowing handles to be freed in any order.
- **Controlled symbol visibility:** On Linux, shared libraries export only `nODBC_*` symbols, enforced by a linker version script and verified in CTest.

## Requirements

- CMake 3.16 or newer
- A C11 compiler and a C++17 compiler (GCC, Clang, or MSVC)
- [nanodbc](https://github.com/nanodbc/nanodbc) (developed and tested against `v3.0.9`)
- An ODBC driver manager (unixODBC or iODBC on Unix; built in on Windows) and an ODBC driver for your target database

On Debian or Ubuntu:

```bash
sudo apt-get install cmake g++ unixodbc-dev libsqliteodbc
```

`libsqliteodbc` provides a SQLite ODBC driver useful for running tests.

To build and install nanodbc:

```bash
git clone --branch v3.0.9 https://github.com/nanodbc/nanodbc.git
cmake -S nanodbc -B nanodbc/build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DNANODBC_FORCE_LIBCXX=OFF \
      -DNANODBC_BUILD_TESTS=OFF -DNANODBC_BUILD_EXAMPLES=OFF
cmake --build nanodbc/build -j
sudo cmake --install nanodbc/build
```

## Building

Clone the repository and build with CMake:

```bash
git clone https://github.com/agentlans/nanodbc_c.git
cd nanodbc_c
cmake -S . -B build
cmake --build build -j
```

If no `CMAKE_BUILD_TYPE` is specified, the build defaults to `Release`.

`nanodbc_c` resolves `nanodbc` using the first matching strategy below:

1. `-DNANODBC_SOURCE_DIR=/path/to/nanodbc` — builds nanodbc from source as a subproject.
2. Installed CMake package — pass `-DCMAKE_PREFIX_PATH=/path/to/prefix` if installed outside standard search paths.
3. `-DNANODBC_INCLUDE_DIR=... -DNANODBC_LIBRARY=...` — uses a prebuilt header and library directly.

### CMake Options

| Option | Default | Description |
| :--- | :--- | :--- |
| `BUILD_SHARED_WRAPPER` | `OFF` | Build a shared library (`libnanodbc_c.so` / `nanodbc_c.dll`) instead of a static library. |
| `BUILD_TESTING` | `ON` | Build `test_nanodbc_c` and register CTest targets. |
| `NANODBC_C_BUILD_EXAMPLES` | `ON` | Build `examples/quickstart.c`. |
| `NANODBC_C_WARNINGS_AS_ERRORS` | `OFF` | Enable `-Werror` / `/WX` (enabled in CI). |
| `NANODBC_C_INSTALL` | `ON` (when top-level) | Generate installation rules. |
| `NANODBC_SOURCE_DIR` | *(empty)* | Path to a nanodbc source tree to build as a subproject. |
| `NANODBC_TEST_CONN_STR` | *(empty)* | ODBC connection string used by CTest. |

### Installing and Consuming via CMake

```bash
cmake --install build --prefix /usr/local
```

This installs `nanodbc_c.h`, the built library, and (when nanodbc came from an installed package) a CMake package configuration:

```cmake
project(my_app C CXX)
find_package(nanodbc_c 1 REQUIRED)
target_link_libraries(my_app PRIVATE nanodbc_c::nanodbc_c)
```

`CXX` is required in `project()` when linking the static library. When using a vendored nanodbc (`NANODBC_SOURCE_DIR`), the header and library are still installed, though the CMake package is not generated. You can also add this repository directly via `add_subdirectory()` and link `nanodbc_c::nanodbc_c`.

When linking the **static** library outside CMake, also link nanodbc, your ODBC driver manager, and the C++ standard library:

```bash
-lnanodbc_c -lnanodbc -lodbc -lstdc++
```

## API Overview

See [`nanodbc_c.h`](nanodbc_c.h) for full function signatures and documentation.

### Conventions

| Topic | Behaviour |
| :--- | :--- |
| Status codes | `NODBC_OK` (`0`) and `NODBC_NO_DATA` (`1`) indicate success. Negative values indicate errors (`NODBC_ERR_INVALID_ARG`, `NODBC_ERR_DB`, `NODBC_ERR_TRUNCATED`, `NODBC_ERR_INTERNAL`). `nODBC_status_str()` returns a human-readable name. |
| Error messages | `nODBC_last_error(conn)` returns the last error message on a connection; `nODBC_last_error(NULL)` returns the last error on the calling thread (useful when `nODBC_connect` fails). Messages persist until the next error occurs. |
| Out-parameters | Reset on entry so callers do not observe stale or uninitialized values on failure. |
| Strings | UTF-8 encoded and NUL-terminated. Passing `buf = NULL, buf_len = 0` queries the required length. On `NODBC_ERR_TRUNCATED`, `*out_len` holds the full length—retry with a buffer of at least `*out_len + 1` bytes. |
| NULL values | Getters set `*out_is_null`. When `has_fallback` is true, the output value is set to `fallback`; otherwise it defaults to `0` or `""`. |
| Indexing | Column and parameter indices are 0-based. |
| Lifetimes | Free handles with `nODBC_res_free`, `nODBC_stmt_free`, `nODBC_tx_free`, and `nODBC_disconnect`. All accept `NULL` and can be called in any order; the underlying ODBC connection closes once the last referencing handle is released. |
| Threading | Use a given connection and its child handles from one thread at a time. Independent connections are safe to use concurrently across threads. |

### Function Groups

| Group | Functions |
| :--- | :--- |
| Connection | `nODBC_connect`, `nODBC_connect_dsn`, `nODBC_disconnect`, `nODBC_driver_name`, `nODBC_exec` |
| Result set | `nODBC_res_next`, `nODBC_res_columns`, `nODBC_res_column_name`, `nODBC_res_affected_rows`, `nODBC_res_rowset_size`, `nODBC_res_free` |
| Column getters (`_idx` / `_name`) | `nODBC_get_int_*`, `nODBC_get_i64_*`, `nODBC_get_double_*`, `nODBC_get_str_*`, `nODBC_get_date_*`, `nODBC_get_timestamp_*` |
| Statements | `nODBC_stmt_new`, `nODBC_stmt_prepare`, `nODBC_stmt_exec`, `nODBC_stmt_transact`, `nODBC_stmt_free` |
| Parameter binding | `nODBC_bind_int`, `nODBC_bind_i64`, `nODBC_bind_double`, `nODBC_bind_str`, `nODBC_bind_null`, `nODBC_bind_int_batch`, `nODBC_bind_i64_batch`, `nODBC_bind_float_batch`, `nODBC_bind_double_batch`, `nODBC_bind_str_rows` |
| Transactions | `nODBC_tx_begin`, `nODBC_tx_commit`, `nODBC_tx_rollback`, `nODBC_tx_free` |
| Errors | `nODBC_last_error`, `nODBC_status_str` |

### Reading a String of Unknown Length

```c
size_t len = 0;
nODBC_Status st = nODBC_get_str_idx(res, 0, false, NULL, NULL, 0, &len, NULL);
if (st == NODBC_ERR_TRUNCATED) {
    char* buf = malloc(len + 1);
    st = nODBC_get_str_idx(res, 0, false, NULL, buf, len + 1, &len, NULL);
    /* use buf */
    free(buf);
}
```

### Known Limitations

- `nODBC_exec` and `nODBC_stmt_exec` return a result handle only for statements that produce a result set, so `nODBC_res_affected_rows` is not available for `INSERT`, `UPDATE`, or `DELETE` statements.
- Only a single result set per statement is exposed; multi-result-set iteration is not supported.
- Binary (`BLOB`) columns and `TIME` values are not yet supported.

## Testing

Running the ODBC integration tests requires a configured ODBC driver. For example, with the SQLite ODBC driver:

```bash
cmake -S . -B build -DNANODBC_TEST_CONN_STR="Driver=SQLite3;Database=/tmp/nanodbc_c_test.db;"
cmake --build build -j
ctest --test-dir build --output-on-failure
```

You can also supply the connection string at runtime via `NANODBC_TEST_CONN_STR` (or `NODBC_TEST_CONN_STR`) or as a command-line argument to `build/test_nanodbc_c`. If no connection string is provided, the ODBC test suite is marked as **skipped**.

| Test Target | Coverage |
| :--- | :--- |
| `test_nanodbc_c_odbc` | End-to-end C test suite covering types, `NULL`s and fallbacks, string truncation (including UTF-8 boundaries), batch binding, transactions, error reporting, and invalid arguments. |
| `example_quickstart` | Builds and runs `examples/quickstart.c` and verifies its output. |
| `test_nanodbc_c_exported_symbols` | Linux shared builds only: verifies that `libnanodbc_c.so` exports only `nODBC_*` symbols. |

CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs the test suite across GCC and Clang in both static and shared configurations, including builds with AddressSanitizer and UndefinedbehaviourSanitizer.

## Project Layout

| Path | Description |
| :--- | :--- |
| `nanodbc_c.h` | Public C11 header (sole header required by consumers) |
| `nanodbc_c.cpp` | C ABI boundary: argument validation, type conversions, and exception barrier |
| `nodbc_c_adapter.h/.cpp` | Internal C++ wrapper over nanodbc: UTF-8 handling, binding storage, and error capture |
| `nanodbc_c.map` | GNU `ld` version script restricting exported symbols to `nODBC_*` |
| `examples/` | Example programs |
| `test_nanodbc_c.c` | C test suite |
| `cmake/` | CMake package configuration template and symbol-export check script |

## Licence

MIT License. See [`LICENSE`](LICENSE). `nanodbc` is also licensed under the MIT License.

