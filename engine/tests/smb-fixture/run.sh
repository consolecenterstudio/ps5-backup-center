#!/bin/sh
set -eu
if [ ! -f /.dockerenv ] || [ "$(id -u)" != 0 ]; then
    echo 'Run this fixture inside its disposable Docker container.' >&2
    exit 1
fi
state=$(mktemp -d /tmp/pbc-samba.XXXXXX)
samba_pid=""
cleanup() {
    result=$?
    trap - EXIT HUP INT TERM
    if [ "$result" -ne 0 ] && [ -r "$state/smbd.log" ]; then tail -60 "$state/smbd.log"; fi
    if [ -n "$samba_pid" ]; then
        /bin/kill -TERM -- "-$samba_pid" 2>/dev/null || true
        attempt=0
        while /bin/kill -0 -- "-$samba_pid" 2>/dev/null && [ "$attempt" -lt 20 ]; do
            attempt=$((attempt + 1))
            sleep 0.1
        done
        /bin/kill -KILL -- "-$samba_pid" 2>/dev/null || true
        wait "$samba_pid" 2>/dev/null || true
    fi
    rm -rf -- "$state"
    exit "$result"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
chmod 0755 "$state"
for directory in private state lock run cache share; do mkdir "$state/$directory"; done
mkdir -p /run/samba/ncalrpc
chmod 0700 "$state/private"
chown pbcfixture "$state/share"
config="$state/samba.conf"
credentials="$state/credentials"
sed "s|@STATE@|$state|g" /src/engine/tests/smb-fixture/samba.conf > "$config"
password=$(od -An -N24 -tx1 /dev/urandom | tr -d ' \n')
umask 077
printf 'username=pbcfixture\npassword=%s\n' "$password" > "$credentials"
printf '%s\n%s\n' "$password" "$password" | smbpasswd -c "$config" -s -a pbcfixture
# Samba must have its own process group so shutdown cannot terminate this runner.
setsid /usr/sbin/smbd --foreground --no-process-group --configfile="$config" &
samba_pid=$!
attempt=0
until smbclient //127.0.0.1/synthetic --authentication-file="$credentials" -c pwd >/dev/null 2>&1; do
    attempt=$((attempt + 1))
    if ! kill -0 "$samba_pid" 2>/dev/null || [ "$attempt" -ge 12 ]; then
        if [ -r "$state/smbd.log" ]; then tail -60 "$state/smbd.log"; fi
        smbclient //127.0.0.1/synthetic --authentication-file="$credentials" -c pwd
        exit 1
    fi
    sleep 1
done
export PBC_SMB_TEST_HOST=127.0.0.1 PBC_SMB_TEST_SHARE=synthetic PBC_SMB_TEST_CREDENTIALS="$credentials" PBC_SMB_TEST_ISOLATED=1
/usr/sbin/smbd --version
sh /src/engine/tests/run-smb-integration.sh
SANITIZE=1 sh /src/engine/tests/run-smb-integration.sh
