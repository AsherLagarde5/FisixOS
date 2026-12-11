#!/usr/bin/env python3
"""FisixOS ARM64 QEMU boot test.

Boots kernel_arm.bin under qemu-system-aarch64 -machine virt,
drives the serial shell, and checks the log for the markers that
prove each subsystem actually ran (not just compiled):
  - kernel banner + FDT parse + GICv2 + generic timer init
  - shell prompt, info/dt/a10/mem/echo commands
  - timer ticks increasing AND timer_irqs > 0 AND uart_rx_irqs > 0
    (proves the GIC dispatched real IRQs, not just polling)
  - BRK + SVC exception recovery
  - PSCI SYSTEM_OFF exits QEMU (returncode 0)
Writes the full serial log to qemu_arm64.log next to this script.
Exit 0 only if every check passes.
"""
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BIN = HERE / "kernel_arm.bin"
LOG = HERE / "qemu_arm64.log"

CHECKS = []


def check(name, ok):
    CHECKS.append((name, bool(ok)))
    print(f"[{'PASS' if ok else 'FAIL'}] {name}")
    return ok


def main():
    if not BIN.exists():
        print(f"missing {BIN} -- run make first")
        return 1

    cmd = [
        "qemu-system-aarch64",
        "-machine", "virt",
        "-cpu", "cortex-a57",
        "-m", "512",
        "-nographic",
        # -serial stdio (NOT mon:stdio): stdin must reach the guest
        # UART, not the QEMU monitor.
        "-serial", "stdio",
        "-monitor", "none",
        "-kernel", str(BIN),
    ]
    proc = subprocess.Popen(
        cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1,
    )
    out_lines = []

    def reader():
        try:
            for line in proc.stdout:
                out_lines.append(line)
        except Exception:
            pass

    t = threading.Thread(target=reader, daemon=True)
    t.start()

    def send(s, wait=1.0):
        time.sleep(wait)
        try:
            proc.stdin.write(s)
            proc.stdin.flush()
        except BrokenPipeError:
            pass

    try:
        send("info\n", 2.0)
        send("ticks\n", 1.0)
        send("ticks\n", 1.5)
        send("dt\n", 0.7)
        send("a10\n", 0.7)
        send("mem\n", 0.7)
        send("echo hello-arm64\n", 0.7)
        send("fault\n", 0.7)
        send("svc\n", 0.7)
        send("delay 200\n", 0.7)
        send("poweroff\n", 1.0)
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
    finally:
        if proc.poll() is None:
            proc.kill()
        try:
            proc.stdin.close()
        except Exception:
            pass
        t.join(timeout=2)

    log = "".join(out_lines)
    LOG.write_text(log)
    print(f"--- log: {LOG} ({len(log)} bytes) ---")

    ok = True
    ok &= check("kernel banner", "[FisixOS] ARM64 kernel starting" in log)
    ok &= check("device tree parsed", "Device tree parsed" in log)
    ok &= check("FDT ram found", "FDT: ram base=" in log and "(from DT)" in log)
    ok &= check("GICv2 init", "GICv2: dist=" in log)
    ok &= check("generic timer init", "Generic timer:" in log)
    ok &= check("shell prompt", "fisix> " in log)
    ok &= check("info command", "CPU: MIDR=" in log)
    ok &= check("dt command", "virtio-mmio nodes=" in log)
    ok &= check("a10 command", "Apple A10 Fusion" in log)
    ok &= check("echo command", "hello-arm64" in log)
    ok &= check("BRK exception + recovery",
                "EXCEPTION sync:" in log and "back from BRK" in log)
    ok &= check("SVC exception + recovery", "back from SVC" in log)

    ticks = [int(m.group(1)) for m in re.finditer(r"ticks=(\d+)", log)]
    ok &= check(f"timer ticks increase ({ticks})",
                len(ticks) >= 2 and ticks[-1] > ticks[0])
    m = re.search(r"timer_irqs=(\d+)", log)
    ok &= check("timer IRQs fired",
                m is not None and int(m.group(1)) > 0)
    m = re.search(r"uart_rx_irqs=(\d+)", log)
    ok &= check("UART RX IRQs fired",
                m is not None and int(m.group(1)) > 0)
    ok &= check("QEMU exited via PSCI poweroff", proc.returncode == 0)

    failed = [n for n, v in CHECKS if not v]
    print(f"RESULT: {len(CHECKS) - len(failed)}/{len(CHECKS)} checks passed")
    if failed:
        print("FAILED: " + ", ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
