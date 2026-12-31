#!/bin/sh
# Host tests: run on a Linux PC (or WSL) with gcc. No phone, no head unit, no QEMU.
#   tests/run.sh [output folder] [test name ...]
# The TLS test needs the mbedTLS sources in aa/mbedtls or MBEDTLS=<folder>. With all third-party sources
# in aa/ and ffmpeg, the whole program is tested too.
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-/tmp/en1_tests}
[ $# -gt 0 ] && shift
export HERE OUT
exec make -f "$HERE/Makefile" -s -k -j"$(nproc)" -O ${*:-all}
