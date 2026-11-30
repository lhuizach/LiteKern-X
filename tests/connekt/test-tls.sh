#!/bin/sh
# LiteConnekt's TLS, checked (connekt/tls.c). Needs gcc and OpenSSL's
# development files (Debian: libssl-dev). Run from anywhere:
#
#   sh tests/connekt/test-tls.sh
#
# It uses this computer's own network only, and a temporary folder.
set -eu
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/keys"
${CC:-gcc} -std=gnu11 -O2 -g -Wall -Wextra -Werror -I"$repo" \
    "$repo/connekt/tls.c" "$repo/tests/connekt/tls_test.c" -o "$work/tls_test" -lssl -lcrypto
"$work/tls_test" "$work/keys"
