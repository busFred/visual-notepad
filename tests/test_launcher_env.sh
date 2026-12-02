#!/bin/sh
# The .deb's launcher (written by scripts/package-deb.sh) points the bundled
# libcups at the system's CUPS as libcups 2.4 itself chooses a server
# (cups/usersys.c, _cupsSetDefaults and cups_finalize_client_conf):
# $CUPS_SERVER wins over ServerName in ~/.cups/client.conf, which wins over
# ServerName in $CUPS_SERVERROOT/client.conf (else /etc/cups); only with
# none of those the scheduler's socket.
# Runs the launcher against a fake /etc/cups, /run/cups and /var/run/cups.
# Usage: test_launcher_env.sh <source dir>
set -eu

script="$1/scripts/package-deb.sh"
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 makes the socket"; exit 77; }

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

# The launcher as package-deb.sh writes it, its paths moved under $root and
# printing the CUPS settings instead of starting the app.
sed -n "/^cat >\"\$stage\/usr\/bin\/visnotepad\" <<'EOF'\$/,/^EOF\$/p" "$script" | sed '1d;$d' \
    | sed -e "s#/etc/cups#$root&#g" -e "s#\(/var\)\{0,1\}/run/cups#$root&#g" -e "s#/usr/share/cups#$root&#g" \
          -e 's#^exec /opt/visnotepad/bin/visnotepad.*#env | grep "^CUPS_" | LC_ALL=C sort#' >"$root/launcher"
grep -q 'CUPS_' "$root/launcher" || { echo "FAIL: launcher not found in $script"; exit 1; }

mkdir -p "$root/etc/cups" "$root/run/cups" "$root/usr/share/cups" "$root/home/.cups" "$root/custom"
python3 -c 'import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$root/run/cups/cups.sock"

failures=0
# check <description> <expected lines, ;-separated> [VAR=value ...]
check() {
    what=$1 expected=$2
    shift 2
    actual=$(env -i HOME="$root/home" PATH="$PATH" "$@" sh "$root/launcher" | tr '\n' ';')
    expected=$(printf '%s' "$expected" | tr ';' '\n' | LC_ALL=C sort | tr '\n' ';')
    if [ "$actual" = "$expected" ]; then
        echo "ok: $what"
    else
        echo "FAIL: $what"
        echo "  expected: $expected"
        echo "  actual:   $actual"
        failures=$((failures + 1))
    fi
}

sock="$root/run/cups/cups.sock"
base="CUPS_DATADIR=$root/usr/share/cups;CUPS_SERVERROOT=$root/etc/cups;CUPS_STATEDIR=$root/run/cups"

check "no client.conf: the socket" "$base;CUPS_SERVER=$sock"

printf '# ServerName printhost\nEncryption Never\n' >"$root/etc/cups/client.conf"
check "client.conf without ServerName: the socket" "$base;CUPS_SERVER=$sock"

printf 'Encryption Never\n  ServerName printhost:631 # the office one\n' >"$root/etc/cups/client.conf"
check "ServerName in /etc/cups/client.conf: libcups' choice" "$base"

rm "$root/etc/cups/client.conf"
printf 'servername printhost\n' >"$root/home/.cups/client.conf"
check "ServerName in ~/.cups/client.conf (any case): libcups' choice" "$base"
rm "$root/home/.cups/client.conf"

printf 'ServerName printhost\n' >"$root/custom/client.conf"
check "CUPS_SERVERROOT kept, its ServerName used" \
    "CUPS_DATADIR=$root/usr/share/cups;CUPS_SERVERROOT=$root/custom;CUPS_STATEDIR=$root/run/cups" \
    CUPS_SERVERROOT="$root/custom"

printf 'Encryption Never\n' >"$root/custom/client.conf"
printf 'ServerName elsewhere\n' >"$root/etc/cups/client.conf"
check "CUPS_SERVERROOT without ServerName: /etc/cups is not read, the socket" \
    "CUPS_DATADIR=$root/usr/share/cups;CUPS_SERVERROOT=$root/custom;CUPS_STATEDIR=$root/run/cups;CUPS_SERVER=$sock" \
    CUPS_SERVERROOT="$root/custom"
rm "$root/etc/cups/client.conf"

check "CUPS_SERVER kept" "$base;CUPS_SERVER=printhost" CUPS_SERVER=printhost
check "CUPS_STATEDIR kept" \
    "CUPS_DATADIR=$root/usr/share/cups;CUPS_SERVERROOT=$root/etc/cups;CUPS_STATEDIR=/somewhere;CUPS_SERVER=$sock" \
    CUPS_STATEDIR=/somewhere

rm "$sock"
check "no socket: libcups' own default" "$base"

# Systems with the older /var/run/cups only.
rmdir "$root/run/cups"
mkdir -p "$root/var/run/cups"
python3 -c 'import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$root/var/run/cups/cups.sock"
check "/var/run/cups: its socket and state" \
    "CUPS_DATADIR=$root/usr/share/cups;CUPS_SERVERROOT=$root/etc/cups;CUPS_STATEDIR=$root/var/run/cups;CUPS_SERVER=$root/var/run/cups/cups.sock"

[ "$failures" -eq 0 ] || { echo "$failures failed"; exit 1; }
