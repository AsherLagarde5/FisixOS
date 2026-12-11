#!/usr/bin/env python3
"""Boot the FisixOS ISO in QEMU headless and check the serial log
for the DEX boot self-test. Drives the whole first-boot flow:
  boot menu -> Liveboot (2) -> first-time setup (throwaway test
  account, in-RAM only, gone on reboot) -> internet skip (3)
  -> login -> no-Wi-Fi (2) -> batch terminal.
Then greps the serial log for DEX SELFTEST lines.
Serial log is kept at ~/workspace/dex-serial.log so it survives /tmp wipes.
Usage: python3 ~/workspace/fisixos/OSC/tools/dex-boot-check.py
"""
import glob, os, socket, subprocess, sys, time

OSC = os.path.expanduser("~/workspace/fisixos/OSC")
SER = os.path.expanduser("~/workspace/dex-serial.log")
MON = os.path.expanduser("~/workspace/dex-mon.sock")

for p in (MON, SER):
    try: os.unlink(p)
    except FileNotFoundError: pass

code = sorted(glob.glob("/usr/share/OVMF/OVMF_CODE*.fd"))[0]
qemu = subprocess.Popen([
    "qemu-system-x86_64", "-m", "512",
    "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
    "-drive", "if=pflash,format=raw,file=OVMF_VARS.fd",
    "-cdrom", "FisixOS.iso",
    "-hdb", "qemu-test-disk.img",
    "-boot", "d", "-net", "none",
    "-display", "none",
    "-monitor", f"unix:{MON},server,nowait",
    "-serial", f"file:{SER}",
], cwd=OSC, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def log():
    try:
        with open(SER, errors="ignore") as f: return f.read()
    except FileNotFoundError: return ""

def sendkey(key):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(MON); s.settimeout(5)
    s.sendall(f"sendkey {key}\n".encode())
    time.sleep(0.12)
    try: s.recv(4096)
    except Exception: pass
    s.close()

def type_str(s):
    for ch in s:
        sendkey(ch)
    sendkey("ret")

def wait_for(needle, timeout=90):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if needle in log():
            return True
        if qemu.poll() is not None:
            return False
        time.sleep(0.5)
    return False

def wait_count(needle, n, timeout=90):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if log().count(needle) >= n:
            return True
        if qemu.poll() is not None:
            return False
        time.sleep(0.5)
    return False

ok = True
def step(name, cond):
    global ok
    print(f"{name}: {cond}")
    if not cond: ok = False
    return cond

try:
    step("boot menu", wait_for("Choice (Enter = Installed, else normal):", 120))
    if ok:
        type_str("2")
    step("username prompt", wait_for("Choose a username:", 90))
    if ok:
        type_str("isotest")  # throwaway test account, liveboot RAM only
    step("password prompt 1", wait_for("Choose a password:", 60))
    if ok:
        type_str("test1234")
    step("password prompt 2 (confirm)", wait_for("Type the password again:", 60))
    if ok:
        type_str("test1234")
    step("internet choice", wait_for("Choose 1, 2 or 3:", 60))
    if ok:
        type_str("3")
    step("login prompt", wait_for("login:", 60))
    if ok:
        type_str("isotest")
    step("login password prompt", wait_for("password:", 60))
    if ok:
        type_str("test1234")
    step("wifi choice", wait_for("Without Wi-Fi", 60))
    if ok:
        type_str("2")
    # Kernel self-tests print around/after login; give the boot time.
    found = False
    t0 = time.time()
    while time.time() - t0 < 120:
        if "DEX SELFTEST" in log():
            found = True
            time.sleep(5)
            break
        if qemu.poll() is not None:
            break
        time.sleep(1)
    t = log()
    print("--- DEX/RING3 lines ---")
    for line in t.splitlines():
        if "DEX SELFTEST" in line or "RING3 SELFTEST" in line:
            print("  " + line)
    print("--- serial tail (last 15 lines) ---")
    for line in t.splitlines()[-15:]:
        print("  " + line)
    print("found DEX SELFTEST:", found)
    both = found and "Hello from Rebound OS" in t and "Hello from PlayEmu" in t
    print("both apps ran:", both)
    sys.exit(0 if (ok and both) else 1)
finally:
    qemu.terminate()
    try: qemu.wait(timeout=10)
    except Exception: qemu.kill()
