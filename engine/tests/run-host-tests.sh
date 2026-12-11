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
"${CC:-cc}" -std=c11 -c "$root/engine/third_party/self_update_sha256.c" -o "$build_dir/sha256.o"
"${CC:-cc}" -std=c11 -O1 -g $sanitizers -w -pthread \
    -DSQLITE_THREADSAFE=1 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_OMIT_DEPRECATED -DSQLITE_DQS=0 \
    -c "$root/engine/third_party/sqlite/sqlite3.c" -o "$build_dir/sqlite3.o"
"${CC:-cc}" -std=c11 -g $sanitizers -pthread \
    -I"$root/engine/tests/ps5_stubs" -I"$root/engine/src" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/garlic_mount_recovery_test.c" "$build_dir/sqlite3.o" -lm \
    -o "$build_dir/garlic_mount_recovery_test"
"$build_dir/garlic_mount_recovery_test"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/legacy_restore_safety_test.cpp" "$root/engine/src/tasks/tasks.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" "$root/engine/src/saves/restore_state.cpp" \
    "$root/engine/src/saves/source_selection.cpp" "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/model/model.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -lm -o "$build_dir/legacy_restore_safety_test"
"$build_dir/legacy_restore_safety_test" "$build_dir/legacy-safety-console"
"${CC:-cc}" -std=c11 -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/tests/ps5_stubs" -I"$root/engine/src" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/garlic_legacy_owner_test.c" "$build_dir/sqlite3.o" -lm -o "$build_dir/garlic_legacy_owner_test"
"$build_dir/garlic_legacy_owner_test" "$build_dir/core-owner-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/legacy_owner_result_test.cpp" "$root/engine/src/saves/restore.cpp" "$root/engine/src/saves/source_selection.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -lm -o "$build_dir/legacy_owner_result_test"
"$build_dir/legacy_owner_result_test" "$build_dir/legacy-owner-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/restore_transaction_test.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/saves/source_selection.cpp" \
    "$root/engine/src/saves/restore_database.cpp" \
    "$root/engine/src/saves/restore_state.cpp" \
    "$root/engine/src/accounts/identity.cpp" "$root/engine/src/accounts/accounts.cpp" \
    "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" \
    "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -pthread \
    -o "$build_dir/restore_transaction_test"
"$build_dir/restore_transaction_test" "$build_dir/console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/restore_database_integrity_test.cpp" \
    "$root/engine/src/saves/restore_database.cpp" "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/saves/source_selection.cpp" "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -o "$build_dir/restore_database_integrity_test"
"$build_dir/restore_database_integrity_test" "$build_dir/database-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/restore_recovery_guard_test.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" \
    "$root/engine/src/core/json.cpp" "$build_dir/sha256.o" \
    -o "$build_dir/restore_recovery_guard_test"
"$build_dir/restore_recovery_guard_test" "$build_dir/recovery-guard-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/verified_restore_preflight_test.cpp" "$root/engine/src/saves/verified_restore.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" "$root/engine/src/saves/restore_database.cpp" \
    "$root/engine/src/saves/restore_state.cpp" "$root/engine/src/saves/source_selection.cpp" \
    "$root/engine/src/accounts/identity.cpp" "$root/engine/src/accounts/accounts.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/store/local.cpp" "$root/engine/src/native_sync/model.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -pthread -o "$build_dir/verified_restore_preflight_test"
"$build_dir/verified_restore_preflight_test" "$build_dir/preflight-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -fno-exceptions \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/sqlite" \
    "$root/engine/tests/native_inspection_test.cpp" "$root/engine/src/native_sync/model.cpp" "$root/engine/src/native_sync/depot.cpp" \
    "$root/engine/src/native_sync/transfer.cpp" "$root/engine/src/native_sync/runtime.cpp" "$root/engine/src/native_sync/controller.cpp" \
    "$root/engine/src/model/model.cpp" "$root/engine/src/plans/plans.cpp" \
    "$root/engine/src/store/remotes.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/saves/restore_database.cpp" "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/saves/source_selection.cpp" "$root/engine/src/accounts/identity.cpp" "$root/engine/src/accounts/accounts.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/core/json.cpp" "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" \
    "$build_dir/sha256.o" "$build_dir/sqlite3.o" -pthread -o "$build_dir/native_inspection_test"
"$build_dir/native_inspection_test" "$build_dir/inspection-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" \
    "$root/engine/tests/legacy_save_source_test.cpp" "$root/engine/src/saves/inspect.cpp" \
    "$root/engine/src/saves/source_selection.cpp" "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -o "$build_dir/legacy_save_source_test"
"$build_dir/legacy_save_source_test" "$build_dir/legacy-source-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -I"$root/engine/src" -I"$root/engine/third_party" \
    "$root/engine/tests/native_sync_test.cpp" \
    "$root/engine/src/native_sync/model.cpp" "$root/engine/src/native_sync/depot.cpp" \
    "$root/engine/src/native_sync/transfer.cpp" "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/native_sync/runtime.cpp" "$root/engine/src/native_sync/controller.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -o "$build_dir/native_sync_test"
"$build_dir/native_sync_test" "$build_dir/native-flow"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/engine/src" -I"$root/engine/third_party" \
    "$root/engine/tests/native_startup_retention_test.cpp" "$root/engine/src/tasks/tasks.cpp" \
    "$root/engine/src/plans/plans.cpp" "$root/engine/src/model/model.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/native_sync/model.cpp" "$root/engine/src/native_sync/depot.cpp" \
    "$root/engine/src/native_sync/transfer.cpp" "$root/engine/src/native_sync/runtime.cpp" "$root/engine/src/native_sync/controller.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" "$root/engine/src/saves/restore_state.cpp" \
    "$root/engine/src/saves/source_selection.cpp" "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -o "$build_dir/native_startup_retention_test"
"$build_dir/native_startup_retention_test" "$build_dir/startup-retention-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -I"$root/engine/src" -I"$root/engine/third_party" \
    "$root/engine/tests/native_controller_lifecycle_test.cpp" \
    "$root/engine/src/native_sync/model.cpp" "$root/engine/src/native_sync/depot.cpp" \
    "$root/engine/src/native_sync/transfer.cpp" "$root/engine/src/sync_profiles.cpp" \
    "$root/engine/src/native_sync/runtime.cpp" "$root/engine/src/native_sync/controller.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -o "$build_dir/native_controller_lifecycle_test"
"$build_dir/native_controller_lifecycle_test" "$build_dir/lifecycle-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers -pthread \
    -I"$root/engine/src" -I"$root/engine/third_party" \
    "$root/engine/tests/native_runtime_test.cpp" \
    "$root/engine/src/native_sync/runtime.cpp" "$root/engine/src/native_sync/controller.cpp" \
    "$root/engine/src/native_sync/model.cpp" "$root/engine/src/native_sync/depot.cpp" \
    "$root/engine/src/native_sync/transfer.cpp" "$root/engine/src/native_sync/archive.cpp" \
    "$root/engine/src/saves/restore_transaction.cpp" "$root/engine/src/saves/source_selection.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/store/local.cpp" \
    "$root/engine/src/core/fs.cpp" "$root/engine/src/core/util.cpp" "$root/engine/src/core/json.cpp" \
    "$build_dir/sha256.o" -o "$build_dir/native_runtime_test"
"$build_dir/native_runtime_test" "$build_dir/native-console"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -g $sanitizers \
    -ffunction-sections -fdata-sections $link_gc \
    -I"$root/app/src" -I"$root/engine/src" \
    "$root/engine/tests/native_tv_test.cpp" "$root/app/src/ui_native_sync.cpp" \
    "$root/engine/src/core/json.cpp" -o "$build_dir/native_tv_test"
"$build_dir/native_tv_test"
