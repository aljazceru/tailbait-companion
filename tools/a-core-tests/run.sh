#!/usr/bin/env bash
# Host unit tests for the Track A detection-core fixes (A0/A1/A2).
# Compiles src/brain.cpp unmodified against tools/a-core-tests/shim — no
# Arduino, no PlatformIO, no hardware.
#
# This machine has no g++ driver and no libstdc++ headers, but it does have
# gcc plus a gcc-11 cc1plus (gnome snap) and the libstdc++.so.6 runtime, and
# the shim deliberately avoids all C++ std headers. Plain `g++` is used when
# available so the script stays portable.
set -euo pipefail
cd "$(dirname "$0")"

CC1PLUS=/snap/gnome-42-2204/247/usr/lib/gcc/x86_64-linux-gnu/11
GCCINTERNAL=/usr/lib/gcc/x86_64-linux-gnu/13/include   # stddef.h & friends
STDCPP=$(ldconfig -p | awk '/libstdc\+\+\.so\.6 /{print $NF; exit}')
mkdir -p build

if command -v g++ >/dev/null 2>&1; then
  CXX=(g++)
elif [ -x "$CC1PLUS/cc1plus" ]; then
  CXX=(gcc -B"$CC1PLUS" -x c++)
else
  echo "no host C++ compiler (need g++, or gcc + $CC1PLUS/cc1plus)" >&2
  exit 1
fi

# -isystem: snap cc1plus relocates itself and loses its internal headers;
# -x none: with the gcc+cc1plus fallback, -x c++ would otherwise make the
# compiler try to *parse* libstdc++.so.6 as a C++ source file.
"${CXX[@]}" -std=gnu++11 -Wall -Wextra -Ishim -I../../src \
  -isystem "$GCCINTERNAL" \
  test_brain.cpp ../../src/brain.cpp util_host.cpp -x none \
  -o build/test_brain ${STDCPP:+$STDCPP}

./build/test_brain
