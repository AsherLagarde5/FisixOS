#!/bin/bash
# Flame-Go test suite: mirrors C Flame's tests/test.sh.
# Each case runs a shipped .fse with scripted stdin and checks
# its expected output. CliPong must play live (draw, quit on q),
# not just print once.
set -u
cd "$(dirname "$0")/.."
PASS=0; FAIL=0
run_case() {
  local name="$1" fse="$2" input="$3" expect="$4" root="${5:-/tmp/flame-go-test-root}"
  mkdir -p "$root"
  out=$(printf '%b' "$input" | timeout 5 ./flame-go "$fse" --root "$root" 2>/tmp/flame-go-test.err)
  rc=$?
  if [ $rc -ne 0 ]; then echo "FAIL $name: exit=$rc"; head -3 /tmp/flame-go-test.err; FAIL=$((FAIL+1)); return; fi
  if echo "$out" | grep -q "$expect"; then echo "PASS $name"; PASS=$((PASS+1));
  else echo "FAIL $name: missing '$expect'"; echo "$out" | head -5; FAIL=$((FAIL+1)); fi
}
rm -rf /tmp/flame-go-test-root; mkdir -p /tmp/flame-go-test-root
echo "hello from sandbox" > /tmp/flame-go-test-root/inside.txt
run_case "hello (Rust)"    ../rust-fse/hello.fse              ""          "Hello from FisixOS, from Rust"
run_case "clipong (Rust)"  ../rust-fse/clipong.fse            "q"         "CLI PONG"
run_case "browsy (C)"      ../../builtin-tools/compiled/browsy.fse   "q\n"  "Browsy"
run_case "nano (C)"        ../../builtin-tools/compiled/nano.fse     "q\n\x03" "Fisix Nano"
run_case "pathify (C)"     ../../builtin-tools/compiled/pathify.fse  "0\n"  "Pathify"
run_case "reterm (C)"      ../../builtin-tools/compiled/reterm.fse   "exit\n" "Goodbye"
# sandbox: reterm can read a file inside --root
printf 'type inside.txt\ndir\nexit\n' > /tmp/flame-go-test.in
out=$(timeout 5 ./flame-go ../../builtin-tools/compiled/reterm.fse --root /tmp/flame-go-test-root < /tmp/flame-go-test.in 2>/dev/null)
if echo "$out" | grep -q "hello from sandbox"; then echo "PASS sandbox file read"; PASS=$((PASS+1));
else echo "FAIL sandbox file read"; echo "$out" | head -5; FAIL=$((FAIL+1)); fi
echo "---- $PASS passed, $FAIL failed ----"
[ $FAIL -eq 0 ]
