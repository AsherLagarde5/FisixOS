#!/bin/sh
# Build Flame-Go.
#   ./build.sh                 # host binary: ./flame-go
#   ./build.sh linux arm64     # cross: flame-go-linux-arm64
#   ./build.sh linux riscv64   # cross: flame-go-linux-riscv64
#   ./build.sh darwin arm64    # cross: flame-go-darwin-arm64 (Apple Silicon)
#   ./build.sh windows amd64   # cross: flame-go-windows-amd64.exe
# Plain `go build`, no C toolchain, no MinGW, no MSVC.
# Needs Go 1.26+ (go.mod requires it; the toolchain auto-downloads).
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
export PATH="$HOME/go-install/go/bin:$PATH"
if [ $# -eq 0 ]; then
  cd "$DIR" && go build -o flame-go .
  ls -l flame-go
  exit 0
fi
GOOS="$1"; GOARCH="$2"
OUT="flame-go-$GOOS-$GOARCH"
[ "$GOOS" = "windows" ] && OUT="$OUT.exe"
cd "$DIR" && GOOS="$GOOS" GOARCH="$GOARCH" go build -o "$OUT" .
ls -l "$OUT"
