#!/bin/sh
# Flame tests: build Flame, then run every shipped .fse on this host.
# Interactive .fse files get scripted stdin (a 'q' keypress) and a
# timeout, so the test never hangs waiting for a keyboard.
# Usage: ./tests/test.sh
set -e
DIR="$(cd "$(dirname "$0")/.." && pwd)"
OSC="$(dirname "$(dirname "$DIR")")"
"$DIR/build.sh" >/dev/null
FLAME="$DIR/flame"
COMPILED="$OSC/builtin-tools/compiled"
ROOT="$(mktemp -d /tmp/flame-test-root.XXXXXX)"
echo "flame test root: $ROOT"
echo "hello file for file I/O tests" > "$ROOT/hello.txt"
pass=0; fail=0
run_fse() {
  name="$1"; file="$2"; input="$3"; expect="$4"
  echo "--- $name ---"
  # Inputs are printf format strings: \n becomes Enter (Flame
  # translates LF to CR, as FisixOS apps expect), \x03 is Ctrl-C.
  out=$(printf '%b' "$input" | timeout 10 "$FLAME" "$file" --root "$ROOT" 2>&1 || true)
  echo "$out" | head -8
  if echo "$out" | grep -q "$expect"; then
    echo "PASS: $name"; pass=$((pass+1))
  else
    echo "FAIL: $name (expected output containing: $expect)"; fail=$((fail+1))
  fi
}
run_fse "hello (Rust)" "$DIR/../rust-fse/hello.fse" "" "Hello from FisixOS, from Rust"
run_fse "clipong (Rust)" "$COMPILED/clipong.fse" "q" "CLI PONG"
run_fse "browsy (C)" "$COMPILED/browsy.fse" "q\\n" "Browsy"
run_fse "nano (C)" "$COMPILED/nano.fse" "q\\n\\x03" "Fisix Nano"
run_fse "pathify (C)" "$COMPILED/pathify.fse" "0\\n" "Pathify"
run_fse "reterm (C)" "$COMPILED/reterm.fse" "exit\\n" "Goodbye"
echo "--- file I/O sandbox ---"
printf 'x' > "$ROOT/inside.txt"
if timeout 5 "$FLAME" "$DIR/../rust-fse/hello.fse" --root "$ROOT" >/dev/null 2>&1; then
  echo "PASS: flame runs with --root"
  pass=$((pass+1))
else
  echo "FAIL: flame with --root"; fail=$((fail+1))
fi
echo "=== $pass passed, $fail failed ==="
rm -rf "$ROOT"
[ "$fail" -eq 0 ]
