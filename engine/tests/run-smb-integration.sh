#!/bin/sh
set -eu
if [ "${PBC_SMB_TEST_ISOLATED:-}" != 1 ] || [ "${PBC_SMB_TEST_HOST:-}" != 127.0.0.1 ] ||
   [ "${PBC_SMB_TEST_SHARE:-}" != synthetic ] || [ ! -f /.dockerenv ]; then
    echo 'Use the disposable authenticated Samba fixture for this test.' >&2
    exit 1
fi
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/pbc-smb-tests.XXXXXX")
trap 'rm -rf -- "$build_dir"' EXIT HUP INT TERM
sanitizers=""
if [ "${SANITIZE:-0}" = 1 ]; then
    sanitizers="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g"
fi
config="$root/engine/third_party/libsmb2/pbc_smb2_config.h"
if [ "$(uname -s)" = Linux ]; then
    sed '/^#define HAVE_SOCK_SIN_LEN /d' "$config" > "$build_dir/smb-config.h"
    config="$build_dir/smb-config.h"
fi
for source in "$root"/engine/third_party/libsmb2/lib/*.c; do
    "${CC:-cc}" -std=gnu11 -w $sanitizers -include "$config" \
        -I"$root/engine/third_party/libsmb2/include" -I"$root/engine/third_party/libsmb2/include/smb2" \
        -I"$root/engine/third_party/libsmb2/lib" -c "$source" -o "$build_dir/$(basename "$source").o"
done
"${CC:-cc}" $sanitizers -c "$root/engine/third_party/self_update_sha256.c" -o "$build_dir/sha256.o"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pthread $sanitizers \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/libsmb2/include" \
    "$root/engine/tests/smb_coordination_test.cpp" "$root/engine/src/store/smb.cpp" \
    "$root/engine/src/native_sync/depot.cpp" "$root/engine/src/native_sync/model.cpp" \
    "$root/engine/src/native_sync/archive.cpp" "$root/engine/src/saves/source_selection.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/core/json.cpp" \
    "$root/engine/src/core/util.cpp" "$root/engine/src/core/fs.cpp" \
    "$build_dir"/*.o -o "$build_dir/smb_coordination_test"
"$build_dir/smb_coordination_test"
