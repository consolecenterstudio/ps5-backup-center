#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/pbc-sync-tests.XXXXXX")
trap 'rm -rf -- "$build_dir"' EXIT HUP INT TERM

sanitizers=""
link_gc="-Wl,--gc-sections"
if [ "$(uname -s)" = Darwin ]; then link_gc="-Wl,-dead_strip"; fi
if [ "${SANITIZE:-0}" = 1 ]; then
    sanitizers="-fsanitize=address,undefined -fno-omit-frame-pointer"
fi
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -I"$root/engine/src" \
    "$root/engine/tests/sync_profiles_test.cpp" \
    "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/core/json.cpp" \
    -o "$build_dir/sync_profiles_test"
"$build_dir/sync_profiles_test"
"${CC:-clang}" -std=c11 -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -Wall -Wextra -Werror -g $sanitizers \
    -ffunction-sections -fdata-sections $link_gc -pthread \
    -I"$root/engine/tests/support" -I"$root/engine/src" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/garlic_owner_lookup_test.c" -o "$build_dir/garlic_owner_lookup_test"
"$build_dir/garlic_owner_lookup_test" "$build_dir/duplicate-username.dat"
"${CC:-clang}" -std=c11 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/tests/support" -I"$root/engine/src" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/garlic_mount_recovery_test.c" -lsqlite3 -o "$build_dir/garlic_mount_recovery_test"
"$build_dir/garlic_mount_recovery_test"
"${CC:-cc}" -std=c11 -c "$root/engine/third_party/self_update_sha256.c" -o "$build_dir/sha256.o"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/legacy_save_source_test.cpp" "$root/engine/src/saves/inspect.cpp" \
    "$root/engine/src/saves/restore.cpp" "$root/engine/src/accounts/accounts.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -lsqlite3 -o "$build_dir/legacy_save_source_test"
"$build_dir/legacy_save_source_test" "$build_dir/legacy-source-console"

legacy_sqlite_link="$build_dir/sqlite3.o"
if [ ! -f "$legacy_sqlite_link" ]; then legacy_sqlite_link="-lsqlite3"; fi
"${CC:-cc}" -std=c11 -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/tests/ps5_stubs" -I"$root/engine/tests/support" -I"$root/engine/src" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/garlic_legacy_owner_test.c" $legacy_sqlite_link -lm -o "$build_dir/garlic_legacy_owner_test"
"$build_dir/garlic_legacy_owner_test" "$build_dir/core-owner-console"
legacy_source_selection=""
if [ -f "$root/engine/src/saves/source_selection.cpp" ]; then legacy_source_selection="$root/engine/src/saves/source_selection.cpp"; fi
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/legacy_owner_result_test.cpp" "$root/engine/src/saves/restore.cpp" $legacy_source_selection \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" $legacy_sqlite_link -lm -o "$build_dir/legacy_owner_result_test"
"$build_dir/legacy_owner_result_test" "$build_dir/legacy-owner-console"
