#!/bin/sh
# Build Flame on Linux / macOS.
#   ./build.sh            -> flame
# Needs gcc or clang. On Apple Silicon this builds an arm64 Flame
# binary; .fse files are x86-64, so run it under Rosetta 2
# (arch -x86_64 ./flame ...) or build an x86-64 Flame with
#   ./build.sh x86_64
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
CC="${CC:-cc}"
ARCH="${1:-}"
if [ "$ARCH" = "x86_64" ]; then
  "$CC" -O2 -Wall -Wextra -arch x86_64 -o "$DIR/flame" "$DIR/src/flame.c" 2>/dev/null \
    || "$CC" -O2 -Wall -Wextra -m64 -o "$DIR/flame" "$DIR/src/flame.c"
else
  "$CC" -O2 -Wall -Wextra -o "$DIR/flame" "$DIR/src/flame.c"
fi
ls -l "$DIR/flame"
"$DIR/flame" --help
