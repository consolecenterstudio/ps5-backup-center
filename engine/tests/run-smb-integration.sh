#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/pbc-smb-tests.XXXXXX")
trap 'rm -rf -- "$build_dir"' EXIT HUP INT TERM
config="$root/engine/third_party/libsmb2/pbc_smb2_config.h"
if [ "$(uname -s)" = Linux ]; then
    sed '/^#define HAVE_SOCK_SIN_LEN /d' "$config" > "$build_dir/smb-config.h"
    config="$build_dir/smb-config.h"
fi
for source in "$root"/engine/third_party/libsmb2/lib/*.c; do
    "${CC:-cc}" -std=gnu11 -w -include "$config" \
        -I"$root/engine/third_party/libsmb2/include" -I"$root/engine/third_party/libsmb2/include/smb2" \
        -I"$root/engine/third_party/libsmb2/lib" -c "$source" -o "$build_dir/$(basename "$source").o"
done
"${CC:-cc}" -c "$root/engine/third_party/self_update_sha256.c" -o "$build_dir/sha256.o"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pthread \
    -I"$root/engine/src" -I"$root/engine/third_party" -I"$root/engine/third_party/libsmb2/include" \
    "$root/engine/tests/smb_coordination_test.cpp" "$root/engine/src/store/smb.cpp" \
    "$root/engine/src/native_sync/depot.cpp" "$root/engine/src/native_sync/model.cpp" \
    "$root/engine/src/sync_profiles.cpp" "$root/engine/src/core/json.cpp" \
    "$root/engine/src/core/util.cpp" "$root/engine/src/core/fs.cpp" \
    "$build_dir"/*.o -o "$build_dir/smb_coordination_test"
"$build_dir/smb_coordination_test"
