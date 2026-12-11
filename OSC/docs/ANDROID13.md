# Android 13 apps on Rebound OS

Android 13 = **API level 33**. This document is the honest
answer to "make Rebound work with Android apps that work with
Android 13": what was built, what it can and cannot do, and the
roadmap to apps actually running.

## Short version

**No Android app executes on Rebound OS yet.** What exists now
is a real, tested **APK inspector + compatibility layer**:

- Rebound can open any APK, read its manifest, and tell you
  exactly what the app needs (API level, permissions, native
  libraries, Play Services) and whether it is the kind of app
  Rebound should run first.
- It cannot run the app's code yet. There is no ART (the Dalvik
  bytecode VM), no Android framework, no Binder IPC, and no
  SurfaceFlinger. Those are the blockers, listed below with
  the realistic path to each.

Do not let the verdict word "CANDIDATE" fool you: it means
"this app is the right shape to run first once the runtime
exists", not "this app runs today".

## What was built (2026-11-30)

| Piece | File | Status |
|---|---|---|
| Kernel APK inspector (freestanding C, no libc, no heap) | `kernel/drivers/apk.c`, `apk.h` | Built, host-tested 113/113 |
| Host-side inspector (Python reference implementation) | `tools/apk_inspect.py` | Tested on 6 real APKs |
| Host test (C, ground truth = `aapt2 dump badging`) | `tools/apk_host_test.c` | **113 checks, 0 failures** |
| Android 13 test app (targetSdk 33, no Play Services, no native code) | `tools/rebound-hello/` | Built, signed, `apksigner verify` passes |

The kernel driver is picked up by the normal build
automatically (`KERNEL_C_SRCS` is a `find kernel -name '*.c'`
wildcard). It was compiled with the kernel's freestanding
flags with no warnings; a full `./build.sh` run was **not**
done in this session because another agent is mid-edit on the
launcher in the same tree — run `./build.sh --x86` after that
work lands to confirm the whole kernel still links.

### What the inspector reads

An APK is a ZIP archive. The inspector:

1. Finds the End Of Central Directory record and walks the
   central directory (stored and DEFLATE entries; DEFLATE uses
   the existing `deb_inflate.c` decoder).
2. Extracts `AndroidManifest.xml` and parses the binary XML
   (AXML): string pool (UTF-8 or UTF-16, up to 1024 strings),
   start/end element chunks, typed attribute values.
3. Reports: package, versionCode/versionName, minSdkVersion,
   targetSdkVersion, activities (and which one is the
   MAIN/LAUNCHER activity), permissions, features,
   uses-library entries, native ABIs (`lib/<abi>/*.so`),
   whether any `.dex` is present, and whether anything
   references Google Play Services (`com.google.android.gms`).

### Verdicts (`apk_assess()`)

| Verdict | Meaning |
|---|---|
| `CANDIDATE` | Pure Java/Kotlin app, minSdk ≤ 33, no Play Services, no native code. Run this kind first. |
| `NEEDS_PLAY_SERVICES` | References `com.google.android.gms`. Needs a Play Services replacement (see below). |
| `NEEDS_NATIVE_ABI` | Ships native `.so` libraries. Needs the native runtime. |
| `TOO_NEW` | minSdk > 33 — the app refuses to install on Android 13 at all. |
| `NO_DEX` | Parses, but has no code to run. |
| `BAD` | Not a parseable APK. |

## Verified results

Ground truth for every row is `aapt2 dump badging` (Android
SDK build-tools 34.0.0). The C inspector agrees with aapt2 on
all of them.

| APK | Package | min / target SDK | Verdict | Notes |
|---|---|---|---|---|
| ReboundHello (built for this job) | com.asher.reboundhello | 24 / **33** | CANDIDATE | 1 activity (LAUNCHER), no permissions, no native code |
| VoidStrike 3D v1.0 | com.asher.voidstrike | 26 / 34 | CANDIDATE | Needs touchscreen feature |
| Dog Translator v1.1 | com.asher.dogtranslator | 26 / 34 | CANDIDATE | RECORD_AUDIO, microphone feature |
| SoundCam v2.0 | com.asher.soundcam | 26 / 35 | CANDIDATE | CAMERA + RECORD_AUDIO; manifest omits versionCode (aapt2 agrees) |
| Luna Launcher v1.0 | com.luna.launcher | 26 / 34 | NEEDS_PLAY_SERVICES | 8 permissions, arm64-v8a native lib, GMS references |
| Cortana 3.3.3.2876 | com.microsoft.cortana | 19 / 29 | NEEDS_PLAY_SERVICES | 100+ activities, 60+ permissions, 2 dex files, arm64-v8a + armeabi-v7a, GMS |

Cortana is the stress case: 470 manifest strings (the C
parser stores up to 1024 strings in a flat 64 KiB buffer —
an earlier 256-string cap silently dropped its package name
and was fixed), 16 activities and 32 permissions kept (the
driver's static caps; the verdict is unaffected).

Negative cases in the host test: empty input, plain text,
a valid ZIP with no manifest, and a truncated APK all fail
with the right error code.

## PlayEmu — the Google Play lie (2026-11-30)

PlayEmu is stage 1 of the Play Services decision: a clean-room
shim that lies to Android apps and says "yea, I'm totally
Google Play". It is **not** Google Play Services — no Google
code, APK, library, or asset is used or copied, and PlayEmu
never talks to any Google server. It answers the app, on the
device, and goes no further.

| Piece | File | Status |
|---|---|---|
| PlayEmu driver (freestanding C) | `kernel/drivers/playemu.c`, `playemu.h` | Built, host-tested 57/57 |
| Host test | `tools/playemu_host_test.c` | **57 checks, 0 failures** |
| GMS-only test app (targetSdk 33) | `tools/playemu-hello/` | Built, signed, `apksigner verify` passes |
| Python inspector flag | `tools/apk_inspect.py --playemu` | Tested on 3 APKs |

### What PlayEmu fakes (the lie)

- **Presence.** `com.google.android.gms` and
  `com.google.android.gsf` report as installed, version
  24.22.12 (code 242212000 — a claimed version, not an
  installed one).
- **Availability.** `GoogleApiAvailability` returns `SUCCESS`
  (0) when PlayEmu is on, `SERVICE_MISSING` (1) when off.
- **Maps client.** The Maps client can initialise against
  PlayEmu — that is the lie.

### What PlayEmu does NOT fake (the honest part)

- **Location.** No fix, ever. PlayEmu will not invent
  coordinates — an app gets "no fix", the same answer a real
  device gives with location off.
- **Sign-in.** No Google account exists on Rebound. Sign-in
  is declined, offline, with no account created.
- **Map tiles.** Tiles come from Google's servers, and
  PlayEmu never talks to Google. No tiles, ever.
- **Push (FCM).** No registration token, no push delivery.
- **Play Integrity / SafetyNet.** Attestation is a verdict
  signed by Google about this device. A local shim cannot
  produce one, and faking a signed verdict would be fraud,
  not a compatibility lie. Apps that require attestation
  fail here, honestly.
- **Billing / ads.** No purchases, no ad fill.

### Verdicts with PlayEmu

`apk_assess()` is unchanged — it judges the APK on its own.
`playemu_reassess()` (in `playemu.h`) re-judges with PlayEmu
on, adding one verdict:

| Verdict | Meaning |
|---|---|
| `PLAYEMU_COVERED` | The app's only blocker was Play Services, and PlayEmu covers it. Still needs the ART/runtime to execute. |

PlayEmu covers GMS, **not native code**: Luna Launcher is
GMS + arm64-v8a, so with PlayEmu it moves from
`NEEDS_PLAY_SERVICES` to `NEEDS_NATIVE_ABI`, not to covered.
The GMS-only test app PlayEmuHello (`com.asher.playemuhello`,
targetSdk 33) goes `NEEDS_PLAY_SERVICES` → `PLAYEMU_COVERED`.

### How it is enabled

- **On by default on Rebound OS** (`--mobile` builds,
  `FISIX_MOBILE`); off by default on plain FisixOS.
- Toggle at runtime in the GUI terminal: `playemu` (status),
  `playemu on`, `playemu off`.
- Inspect any APK with PlayEmu in the picture:
  `python3 tools/apk_inspect.py --playemu app.apk`.

## Which Android 13 apps can work — and which cannot

On **Android 13 itself**, an app works if its `minSdkVersion`
is ≤ 33. That is the only API-level rule; `targetSdkVersion`
can be higher (34, 35) — the app just runs with compatibility
behaviour.

On **Rebound OS**, the same rule applies *once the runtime
exists*, plus three more:

1. **Play Services.** Most commercial Android 13 apps call
   Google Play Services (maps, sign-in, push, ads, billing).
   Rebound has no Play Services. Apps that need it cannot run
   until Rebound has either a microG-style replacement or a
   stub that returns "not available" gracefully. Apps that
   avoid GMS entirely — like ReboundHello, VoidStrike, Dog
   Translator, and SoundCam — are the first candidates.
2. **Native code.** Apps shipping `lib/<abi>/*.so` need those
   libraries loaded. Android native libraries are ELF shared
   objects, but they are built against **bionic** (Android's
   libc), not glibc — FisixOS's ring-3 loader runs glibc
   binaries, so a bionic `.so` cannot just be loaded. It needs
   either a bionic loader or recompilation against glibc.
   On ARM Rebound the ABI is usually `arm64-v8a`; on x86
   Rebound it would be `x86_64`.
3. **Framework APIs.** Even a pure-Java app calls
   `android.app.Activity`, `android.view.View`, sensors,
   camera, audio, etc. None of those exist on Rebound yet.

## Why running an app is hard (the real blocker list)

An Android app is not a Linux program. Running one needs,
in order:

1. **ART** — the Android Runtime executes DEX bytecode
   (classes.dex). This is a full VM with a JIT, garbage
   collector, and verifier. Writing one from scratch is not
   realistic; the path is porting AOSP's ART.
2. **The Android framework** — thousands of Java APIs
   (`android.*`). These live in AOSP's framework jars and
   expect the system services below.
3. **Binder IPC** — Android's inter-process communication.
   Apps talk to system services (ActivityManager,
   WindowManager, PackageManager) over Binder. FisixOS has
   no Binder driver and no multi-process support yet (one
   user process at a time, no fork/execve/clone — see
   docs/RING3.md).
4. **SurfaceFlinger / graphics** — apps draw through a
   compositor, not a raw framebuffer. Rebound's UI is LVGL
   on a framebuffer.
5. **Zygote + system services** — Android boots a Zygote
   process that forks every app, plus a system_server.
   FisixOS has no process model for this yet.
6. **HALs** — camera, audio, sensors, GPS go through
   Android HALs, not Linux drivers.

## The realistic roadmap

The honest path is not "write Android from scratch". It is
the same approach as Waydroid/Anbox on Linux: **run a whole
AOSP userspace (a real Android 13 system image) as a
container on top of FisixOS's Linux-ABI layer**, with the
Rebound launcher as its front door.

| Stage | Work | Depends on |
|---|---|---|
| 1. **Inspect (DONE)** | APK parser, verdicts, test APK (this job) | — |
| 1b. **PlayEmu (DONE)** | Fake Google Play Services: presence + availability lie, honest stubs for location/auth/maps/push/integrity/billing/ads; `PLAYEMU_COVERED` verdict | Stage 1 |
| 2. **Install (DONE)** | `apk` terminal command (`apk list`, `apk info <pkg>`, `apk run <pkg>`); test APKs baked into the kernel by `tools/embed_apk.py` and registered at first use | Stage 1 |
| 2b. **Mini-ART (DONE, first app runs)** | `kernel/drivers/dex.c`: a minimal Dalvik interpreter for a small opcode subset + framework stubs (Activity, TextView, Bundle). Runs `MainActivity.onCreate` of the pure-Java test apps and returns the TextView text. First Android app code executed on Rebound's stack. See "Running an app" below. | Stage 2 |
| 3. **Process model** | Preemptive scheduler, fork/execve/clone, signals — from the 3-month full-OS plan (Dec) | docs/FULL-OS-3-MONTH-PLAN.md |
| 4. **Binder + ashmem** | Binder driver + anonymous shared memory, so Android services can talk | Stage 3 |
| 5. **AOSP container** | Boot a real Android 13 (API 33) system image in a container; Rebound hosts it, LVGL launcher launches its apps | Stages 3–4, ARM Rebound |
| 6. **Play Services decision** | PlayEmu is the answer for the lie layer (done). Real Play Services behaviour (account, push, attestation, billing) still needs the AOSP container or a microG-style replacement | Stage 5 |

Stages 3–6 are months of work, not a session. Stages 1–2b are
done and tested; the next small step is growing the mini-ART
opcode set so more pure-Java apps run.

## Running an app — what actually works now (2026-11-30)

Asher's scope update: "make most apps work". PlayEmu is a
step, not the goal. Here is the honest per-category status
after the mini-ART work:

| Category | Example | Status |
|---|---|---|
| Pure Java/Kotlin, no GMS, no native code | ReboundHello (targetSdk 33) | **RUNS.** `apk run com.asher.reboundhello` executes `MainActivity.onCreate` in the mini-ART and returns the TextView text "Hello from Rebound OS". Verified by the host test (25 checks) and by a real QEMU ISO boot on 2026-11-30: the kernel boot self-test printed `[FisixOS] DEX SELFTEST: com.asher.reboundhello -> TextView='Hello from Rebound OS'` on serial (check: `tools/dex-boot-check.py`). |
| Pure Java/Kotlin + GMS, no native code | PlayEmuHello (targetSdk 33) | **RUNS, with PlayEmu on.** Same path as ReboundHello; PlayEmu covers the GMS blocker (`PLAYEMU_COVERED`), and the mini-ART runs its `onCreate` ("Hello from PlayEmu"). Also verified in the same 2026-11-30 QEMU boot (`[FisixOS] DEX SELFTEST: com.asher.playemuhello -> TextView='Hello from PlayEmu'`). |
| Pure Java/Kotlin, more complex UI | Any app using Views/layouts beyond one TextView, or opcodes outside the mini-ART subset | **Not yet.** The mini-ART only implements the opcodes the two test apps use (see below). Anything else fails with `DEX_ERR_UNSUPPORTED_OPCODE` and the missing opcode is named, so the next opcode to add is always known. |
| Apps with native code | Luna Launcher (arm64-v8a), Cortana (arm64-v8a + armeabi-v7a) | **Does not run.** Native `.so` files are built against bionic, not glibc — FisixOS's ring-3 loader cannot load them. Needs a bionic loader or recompilation. PlayEmu does not cover this. |
| Apps needing real Google backends | Any app needing sign-in, FCM push, Play Integrity, paid billing | **Does not run.** PlayEmu declines these honestly (see PlayEmu section). Needs the AOSP container (stage 5) or a microG-style replacement. |
| Any app, full Android framework | Apps using layouts, fragments, RecyclerView, Jetpack, etc. | **Does not run.** The mini-ART has framework stubs for Activity, TextView, and Bundle only. |

### The mini-ART (`kernel/drivers/dex.c`)

A minimal Dalvik interpreter, freestanding C, no libc, no heap
— the same pattern as `apk.c`. It parses DEX 035 (header,
string/type/method/class tables, code items), finds the
LAUNCHER activity class, runs its `<init>` then `onCreate`
with a null Bundle, and returns the content view's text.

Opcodes implemented (exactly the ones the two test apps use):
`invoke-direct` (0x70), `invoke-virtual` (0x6e),
`invoke-super` (0x6f), `new-instance` (0x22),
`const-string` (0x1a), `return-void` (0x0e). Framework stubs:
`Activity.<init>` / `Activity.onCreate` (no-op),
`Activity.setContentView` (records the view),
`TextView.<init>`, `TextView.setText` (stores the text).
Anything else stops with `DEX_ERR_UNSUPPORTED_OPCODE` and the
offending opcode byte, so the gap is always visible.

Limits, stated plainly: one DEX file per APK (no multidex),
no fields, no arrays, no exceptions, no garbage collection
(objects live in a small static pool), no layouts (only a
programmatic TextView), no rendering of the Android view into
the LVGL GUI yet — `apk run` reports the text in the terminal
and on serial. The interpreter is a compatibility shim for
simple apps, not a replacement for ART.

## How to use it

```sh
# Inspect any APK from the host (Python, no build needed):
python3 tools/apk_inspect.py path/to/app.apk

# Rebuild the Android 13 test app:
cd tools/rebound-hello && ./build-hello-apk.sh
# -> out/ReboundHello.apk (targetSdk 33, signed, verified)

# Run the C host test (ground truth: aapt2):
gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
    tools/apk_host_test.c kernel/drivers/apk.c \
    kernel/drivers/deb_inflate.c -o /tmp/apk_host_test
/tmp/apk_host_test   # 113 checks, 0 failures (2026-11-30)

# Run the mini-ART host test (ground truth: dexdump + aapt2):
gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
    tools/dex_host_test.c kernel/drivers/dex.c \
    kernel/drivers/apk.c kernel/drivers/deb_inflate.c \
    kernel/drivers/apk_embedded.c -o /tmp/dex_host_test
/tmp/dex_host_test   # 25 checks, 0 failures (2026-11-30)

# Run the PlayEmu host test:
gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
    tools/playemu_host_test.c kernel/drivers/playemu.c \
    kernel/drivers/apk.c kernel/drivers/deb_inflate.c \
    -o /tmp/playemu_host_test
/tmp/playemu_host_test   # 57 checks, 0 failures (2026-11-30)
```

On a booted system (batch terminal, `--mobile` or plain):
```sh
apk list                          # embedded APKs + verdicts
apk info com.asher.reboundhello   # describe + PlayEmu line
apk run com.asher.reboundhello    # run onCreate, prints RAN: <text>
playemu                           # PlayEmu status
playemu on / playemu off          # toggle the lie (on by default on --mobile)
```

Boot self-test: every boot runs `dex_selftest()` in the
kernel and prints one line per embedded APK on serial, e.g.
`[FisixOS] DEX SELFTEST: com.asher.reboundhello ->
TextView='Hello from Rebound OS'`. QEMU check script:
`python3 tools/dex-boot-check.py` (drives first-time setup
and login, greps the serial log; needs OVMF + QEMU on the VM).

Kernel API (`kernel/drivers/apk.h`): `apk_parse(data, len,
&info)` fills an `apk_info_t`; `apk_assess(&info)` returns
the verdict; `apk_describe(&info, buf, cap)` formats a
one-line summary for the terminal/launcher.

## Attribution

- APK / AXML formats: public Android documentation and AOSP
  source as format references only. No Android or Google
  proprietary code is used or copied.
- `deb_inflate.c` (reused for DEFLATE entries) is FisixOS's
  own RFC 1951 decoder, written for the `.deb` work.
- Test APKs belong to Asher (VoidStrike, Dog Translator,
  SoundCam, Luna Launcher) or Microsoft (Cortana 3.3.3.2876,
  used here only as a parse fixture).
