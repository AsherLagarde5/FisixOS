#!/usr/bin/env python3
"""apk_inspect.py — inspect an Android APK for Rebound OS.

Reads an APK (a ZIP file) and its binary AndroidManifest.xml
(AXML) and prints what Rebound OS needs to know: package,
version, min/target SDK, permissions, activities, native ABIs,
and whether the app needs Google Play Services.

This is the host-side reference implementation. The same logic
lives in the kernel as kernel/drivers/apk.c (freestanding C, no
libc, no heap) — the two must agree; tools/apk_host_test.c checks
the C version against aapt2 ground truth.

Android 13 = API level 33.

Usage:
    python3 tools/apk_inspect.py [--playemu] <file.apk> [<file2.apk> ...]

    --playemu re-judges each APK with PlayEmu on: an app whose
    only blocker is Play Services is reported PLAYEMU_COVERED
    instead of NEEDS_PLAY_SERVICES (see kernel/drivers/playemu.c).

Exit code: 0 if every APK parsed, 1 otherwise.
"""
import struct
import sys
import zipfile

ANDROID_13_API = 33

# AXML chunk types
CHUNK_STRING_POOL = 0x0001
CHUNK_RESOURCE_MAP = 0x0180
CHUNK_START_NS = 0x0100
CHUNK_END_NS = 0x0101
CHUNK_START_ELEMENT = 0x0102
CHUNK_END_ELEMENT = 0x0103
CHUNK_CDATA = 0x0104

# Typed value data types (Res_value)
TYPE_STRING = 0x03
TYPE_INT_DEC = 0x10
TYPE_INT_HEX = 0x11
TYPE_INT_BOOLEAN = 0x12


def _u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def _u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def _i32(b, o):
    return struct.unpack_from("<i", b, o)[0]


class AxmlError(Exception):
    pass


def parse_string_pool(data, off):
    """Parse a string-pool chunk at off. Returns (strings, next_off)."""
    ctype, hsize, size = _u16(data, off), _u16(data, off + 2), _u32(data, off + 4)
    if ctype != CHUNK_STRING_POOL:
        raise AxmlError("expected string pool, got 0x%04x" % ctype)
    count = _u32(data, off + 8)
    flags = _u32(data, off + 16)
    strings_start = _u32(data, off + 20)
    is_utf8 = bool(flags & 0x100)
    strings = []
    for i in range(count):
        so = off + strings_start + _u32(data, off + 28 + 4 * i)
        if is_utf8:
            # UTF-8: 1-2 byte char count, 1-2 byte byte count, bytes, NUL.
            p = so
            b = data[p]
            p += 2 if (b & 0x80) else 1
            blen = data[p]
            p += 2 if (blen & 0x80) else 1
            if blen & 0x80:
                blen = ((blen & 0x7F) << 8) | data[p]
                p += 1
            strings.append(data[p:p + blen].decode("utf-8", "replace"))
        else:
            # UTF-16: u16 char count, chars, NUL.
            clen = _u16(data, so)
            p = so + 2
            if clen & 0x8000:
                clen = ((clen & 0x7FFF) << 16) | _u16(data, p)
                p += 2
            strings.append(data[p:p + 2 * clen].decode("utf-16-le", "replace"))
    return strings, off + size


def parse_axml(data):
    """Parse binary AndroidManifest.xml. Returns a dict of manifest info."""
    if len(data) < 8 or _u16(data, 0) != 0x0003:
        raise AxmlError("not a binary AndroidManifest.xml (bad magic)")
    off = 8
    strings = []
    info = {
        "package": "", "version_code": -1, "version_name": "",
        "min_sdk": -1, "target_sdk": -1,
        "permissions": [], "activities": [], "features": [],
        "uses_libraries": [], "meta_data": [],
    }
    # element stack: (name, attrs dict) — attrs: name -> value string
    stack = []
    cur_activity = None
    in_launcher_filter = False

    while off + 8 <= len(data):
        ctype = _u16(data, off)
        size = _u32(data, off + 4)
        if size < 8 or off + size > len(data):
            break
        if ctype == CHUNK_STRING_POOL:
            strings, _ = parse_string_pool(data, off)
        elif ctype == CHUNK_START_ELEMENT:
            ns = _i32(data, off + 16)
            name_idx = _i32(data, off + 20)
            name = strings[name_idx] if 0 <= name_idx < len(strings) else "?"
            # attrExt layout (after the 16-byte node header):
            #   attributeStart @24, attributeSize @26, attributeCount @28.
            attr_start = _u16(data, off + 24)
            attr_size = _u16(data, off + 26)
            attr_count = _u16(data, off + 28)
            attrs = {}
            for i in range(attr_count):
                ao = off + 16 + attr_start + i * attr_size
                a_ns = _i32(data, ao)
                a_name_idx = _i32(data, ao + 4)
                a_raw = _i32(data, ao + 8)
                a_size = _u16(data, ao + 12)
                a_type = data[ao + 15]
                a_data = _u32(data, ao + 16)
                a_name = strings[a_name_idx] if 0 <= a_name_idx < len(strings) else "?"
                if a_ns >= 0 and 0 <= a_ns < len(strings):
                    # The android namespace URI is shortened to "android"
                    # so keys read "android:versionCode" etc.
                    ns_str = strings[a_ns]
                    if ns_str == "http://schemas.android.com/apk/res/android":
                        ns_str = "android"
                    a_name = ns_str + ":" + a_name
                if a_type == TYPE_STRING and 0 <= a_data < len(strings):
                    val = strings[a_data]
                elif a_type == TYPE_INT_BOOLEAN:
                    val = "true" if a_data else "false"
                elif a_type in (TYPE_INT_DEC, TYPE_INT_HEX):
                    val = str(a_data)
                elif a_raw >= 0 and 0 <= a_raw < len(strings):
                    val = strings[a_raw]
                else:
                    val = str(a_data)
                attrs[a_name] = val
            if name == "manifest":
                info["package"] = attrs.get("package", "")
                vc = attrs.get("android:versionCode", "")
                vn = attrs.get("android:versionName", "")
                info["version_code"] = int(vc) if vc.lstrip("-").isdigit() else -1
                info["version_name"] = vn
            elif name == "uses-sdk":
                ms = attrs.get("android:minSdkVersion", "")
                ts = attrs.get("android:targetSdkVersion", "")
                info["min_sdk"] = int(ms) if ms.isdigit() else -1
                info["target_sdk"] = int(ts) if ts.isdigit() else -1
            elif name == "uses-permission":
                p = attrs.get("android:name", "")
                if p and p not in info["permissions"]:
                    info["permissions"].append(p)
            elif name == "uses-feature":
                f = attrs.get("android:name", "")
                if f and f not in info["features"]:
                    info["features"].append(f)
            elif name == "uses-library":
                lib = attrs.get("android:name", "")
                if lib and lib not in info["uses_libraries"]:
                    info["uses_libraries"].append(lib)
            elif name == "activity" or name == "activity-alias":
                cur_activity = attrs.get("android:name", "")
                if cur_activity:
                    if cur_activity.startswith("."):
                        cur_activity = info["package"] + cur_activity
                    info["activities"].append(
                        {"name": cur_activity, "launcher": False})
            elif name == "intent-filter":
                in_launcher_filter = True
            elif name == "action" and in_launcher_filter:
                if attrs.get("android:name") == "android.intent.action.MAIN":
                    pass
            elif name == "category" and in_launcher_filter:
                if attrs.get("android:name") == "android.intent.category.LAUNCHER":
                    if info["activities"]:
                        info["activities"][-1]["launcher"] = True
            elif name == "meta-data":
                info["meta_data"].append(attrs.get("android:name", ""))
            stack.append(name)
        elif ctype == CHUNK_END_ELEMENT:
            if stack:
                if stack[-1] == "intent-filter":
                    in_launcher_filter = False
                stack.pop()
        off += size
    # Play Services detection: any string in the pool mentioning GMS,
    # or a uses-library / meta-data naming it.
    gms = any("com.google.android.gms" in s for s in strings)
    gms = gms or any("gms" in lib for lib in info["uses_libraries"])
    info["needs_play_services"] = gms
    info["string_pool"] = strings
    return info


def inspect_apk(path):
    """Inspect one APK file. Returns a report dict."""
    rep = {"path": path, "ok": False, "error": ""}
    try:
        zf = zipfile.ZipFile(path)
    except Exception as e:
        rep["error"] = "not a zip/apk: %s" % e
        return rep
    names = zf.namelist()
    rep["has_dex"] = any(n.endswith(".dex") for n in names)
    rep["dex_files"] = [n for n in names if n.endswith(".dex")]
    rep["has_manifest"] = "AndroidManifest.xml" in names
    # Native libraries: lib/<abi>/xxx.so
    abis = sorted({n.split("/")[1] for n in names
                   if n.startswith("lib/") and n.count("/") >= 2
                   and n.endswith(".so")})
    rep["native_abis"] = abis
    rep["has_native"] = bool(abis)
    if not rep["has_manifest"]:
        rep["error"] = "no AndroidManifest.xml"
        return rep
    try:
        manifest = zf.read("AndroidManifest.xml")
    except Exception as e:
        rep["error"] = "cannot read manifest: %s" % e
        return rep
    try:
        info = parse_axml(manifest)
    except AxmlError as e:
        rep["error"] = "bad manifest: %s" % e
        return rep
    rep.update(info)
    rep.pop("string_pool", None)
    rep["ok"] = True
    # --- Rebound verdict (Android 13 = API 33) ---
    if rep["min_sdk"] > ANDROID_13_API:
        rep["verdict"] = "TOO_NEW"
        rep["verdict_why"] = ("needs Android API %d+, newer than "
                              "Android 13 (API 33)" % rep["min_sdk"])
    elif rep["needs_play_services"]:
        rep["verdict"] = "NEEDS_PLAY_SERVICES"
        rep["verdict_why"] = ("references Google Play Services "
                              "(com.google.android.gms); Rebound has no "
                              "Play Services yet")
    elif rep["has_native"]:
        rep["verdict"] = "NEEDS_NATIVE_ABI"
        rep["verdict_why"] = ("ships native libraries (%s); native "
                              "code needs the Rebound native runtime"
                              % ", ".join(abis))
    elif not rep["has_dex"]:
        rep["verdict"] = "NO_DEX"
        rep["verdict_why"] = "no classes.dex — not a runnable app"
    else:
        rep["verdict"] = "CANDIDATE"
        rep["verdict_why"] = ("pure Java/Kotlin app, no Play Services, "
                              "no native code — the kind Rebound should "
                              "run first, once the ART/runtime exists")
    return rep


def playemu_verdict(rep):
    """Re-judge an inspected APK with PlayEmu on (see
    kernel/drivers/playemu.c: playemu_reassess). An app whose
    ONLY blocker is Play Services becomes PLAYEMU_COVERED;
    native code is still a blocker — PlayEmu covers GMS, not
    .so files. Returns (verdict, why)."""
    if rep["min_sdk"] > ANDROID_13_API:
        return "TOO_NEW", "needs Android API %d+, newer than Android 13" % rep["min_sdk"]
    if rep["needs_play_services"]:
        if rep["has_native"]:
            return ("NEEDS_NATIVE_ABI",
                    "PlayEmu covers the Play Services part, but the "
                    "native libraries (%s) still need the native "
                    "runtime" % ", ".join(rep["native_abis"]))
        if not rep["has_dex"]:
            return "NO_DEX", "no classes.dex — not a runnable app"
        return ("PLAYEMU_COVERED",
                "PlayEmu says 'yea, I'm totally Google Play' — the "
                "Play Services blocker is covered by the lie; the "
                "app still needs the ART/runtime to execute")
    return rep["verdict"], rep["verdict_why"]


def print_report(rep, with_playemu=False):
    print("== %s" % rep["path"])
    if not rep["ok"]:
        print("  ERROR: %s" % rep["error"])
        return
    print("  package:      %s  versionCode=%d versionName='%s'" % (
        rep["package"], rep["version_code"], rep["version_name"]))
    print("  minSdk:       %d   targetSdk: %d  (Android 13 = API 33)" % (
        rep["min_sdk"], rep["target_sdk"]))
    print("  activities:   %s" % ", ".join(
        a["name"] + (" [LAUNCHER]" if a["launcher"] else "")
        for a in rep["activities"]) or "(none)")
    print("  permissions:  %s" % (
        ", ".join(rep["permissions"]) or "(none)"))
    print("  features:     %s" % (", ".join(rep["features"]) or "(none)"))
    print("  uses-library: %s" % (
        ", ".join(rep["uses_libraries"]) or "(none)"))
    print("  dex:          %s" % (
        ", ".join(rep["dex_files"]) or "(none)"))
    print("  native ABIs:  %s" % (
        ", ".join(rep["native_abis"]) or "(none)"))
    print("  Play Svcs:    %s" % ("YES" if rep["needs_play_services"] else "no"))
    print("  verdict:      %s — %s" % (rep["verdict"], rep["verdict_why"]))
    if with_playemu:
        pv, pw = playemu_verdict(rep)
        print("  playemu:      %s — %s" % (pv, pw))


def main(argv):
    args = [a for a in argv[1:] if a != "--playemu"]
    with_playemu = "--playemu" in argv[1:]
    if len(args) < 1:
        print(__doc__)
        return 2
    rc = 0
    for path in args:
        rep = inspect_apk(path)
        print_report(rep, with_playemu)
        if not rep["ok"]:
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv))
