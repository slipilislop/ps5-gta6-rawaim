# Technical Handoff — GTA VI (`PPSA38500 v01.002.001`) Direct 1:1 Raw Mouse Aim

**Author:** `soldsawn`  
**GitHub Repository:** https://github.com/soldsawn/ps5-gta6-rawaim  
**Latest Release:** https://github.com/soldsawn/ps5-gta6-rawaim/releases/latest  
**Target Title / Version:** Grand Theft Auto VI (`PPSA38500`, `v01.002.001`)  
**`VI-Patch` Compatibility:** Fully disjoint from `VI-Patch` (`0x8f692e0..0x8f69fe7`); works simultaneously with 60 FPS + First-Person patches.

---

## 1. Unpacked `eboot.elf` Binary Layout

Unpacked from decrypted fSELF `eboot.bin` using `tools/unpack_fself.py` into `<repo>/work/eboot.elf` (gitignored).

| Segment / Region | Virtual Address (`RVA`) | File Offset | Notes |
| --- | --- | --- | --- |
| `.text` (`PT_LOAD`) | `0x0000000` .. `0x8f692dc` | `0x4000` | Section headers stripped; disassemble slices with `objdump -D -b binary -m i386:x86-64 -M intel --adjust-vma=<va>` |
| `.rodata` | `0x8f6c000` | `0x8f70000` | Math constants (`PI`, `2*PI`, `-PI`, etc.) |
| `.data.rel.ro` | `0x9ecc000` .. `0xa3f0000` | — | Vtables are zero in file; populated at runtime via `R_X86_64_RELATIVE` in `RELA` |
| `.data` / `.bss` | `0xa3f0000` .. `0xe7c54e8` | — | Globals & free `.bss` (`0xe7c0000..0xe7c5480`) |

* **Stripped Metadata:** C++ RTTI and RAGE camera/input strings (`camThirdPerson*`, `INPUT_LOOK_*`) are stripped from `eboot.elf`.
* **`.text` is EXECUTE-ONLY** (`PT_LOAD` flags `--X`; rodata is `R--`, `.data`/`.bss` `RW-`). Code caves may *run* there, but game-side code must never *read data* from `.text`: a data table at `0x08f6a380` read by the pad cave crashed the game at the first pad read (level load). The payload itself can still read/write `.text` because `phys_rw` goes through physical memory. Put read-only tables in the unused rodata tail (`0x09ec8ec0..0x09ecc000`) instead.

---

## 2. Verified RVAs (`PPSA38500 v01.002.001`)

### Camera & Look-Around System
| Symbol / Role | RVA | Verified Behavior & Notes |
| --- | --- | --- |
| `g_camGameplayDirector` | `0x0adb8a30` | `*(uint64_t*)(base + 0xadb8a30)`; `active_cam = *(dir + 0x230)` (`vt = 0xa2df1d8`), unified across hipfire, weapon ADS, and vehicles |
| `camFrame` Builder (`vt+0x108`) | `0x04b9a9a0` | Builds `camFrame` matrix at `[cam+0x20..0x58]` from `[cam+0x3c60]` (pos), `[cam+0x5960]` (lookVec), `[cam+0x42f0]` (up) |
| Component Tick (`vt+0x110`) | `0x04b9acd0` | Iterates component arrays `+0x1a4`, `+0x1b4`, `+0x1c4` (all 25 components live inline inside the ~30 KB `active_cam` struct) |
| `COMP 1a4[5]` Orbit Update | `0x04bd35b0` | `vt = 0x9fb3c80`; performs orbit orientation update, `[-pi, +pi]` heading wrap, and pitch clamping |
| Orbit Add Site (previous hook) | `0x04bd4867` | 13B `c4 c1 78 10 47 fc c4 c1 78 58 5c 24 fc`; superseded by upstream `0x4b97483` |
| **`camLookAroundHelper::Update`** | `0x04b96dc0` | Called by 3rd-person/vehicle/ADS (`0x4bd3e8b`) AND 1st-person (`0x470dc3c`) |
| **Active Hook Site** | **`0x04b97483`** | 13B: `c5 f8 10 43 30 c5 f8 59 03 c5 f8 11 03` (`vmovups xmm0, [rbx+0x30]; vmulps xmm0, xmm0, [rbx]; vmovups [rbx], xmm0`) |
| Hook Return Target | `0x04b97490` | Reads `[rbx+0x3c0] > eps` to set `m_LastLookAroundInputTime` (`[rbx+0x90]`) & `m_IsLookAroundInputActive` (`[rbx+0x94]`) |
| `camLookAroundHelper` Epilogue | `0x04b97525` | End of `0x4b96dc0` (skips clearing `[rbx+0x94]`) |
| Look-Around Reader | `0x04b93806` | Copies `camLookAroundHelper` `+0xaf4` / `+0xe20` into `camGameplayDirector` `+0x274` / `+0x270` |
| Follow-Cam / Auto-Align Helper | `0x04bd4bf4` | Calls `0x470e4a0` -> `0x472e900` (separate high-speed vehicle auto-centering path) |

### Timers, Math & Input (`CPad` / `scePad`)
| Symbol / Role | RVA | Notes |
| --- | --- | --- |
| `g_camTimeMs` (`uint32_t`) | `0x0e799610` | Frame timestamp used by `camLookAroundHelper` (same value across blended cameras in 1 frame) |
| `dt` (`float`) | `0x0e79961c` | Frame timestep (used by `COMP 1b4[1]` `0x4bd2610`) |
| `g_gameTimeMs` (`uint32_t`) | `0x0e768850` | Game ms timer written to `[cam+0x1ca0]` |
| `PI` / `-PI` / `2*PI` | `0x09c7d760` / `0x09c79e28` / `0x09c7c9a0` | Used in orbit angle wrapping |
| `scePadReadState` PLT / GOT | `0x08f67390` / `0x0a3ea780` | Called at `0x06f52802` and `0x084123fd` (`CPad::Update`) |
| `CPad` Array / Active Ptrs | `0x0e064d68` / `0x0e064d48` | Base globals for controller input state |
| `g_camGameplayDirector+0x0c1c` | `0x00000c1c` | `uint8_t` in-vehicle flag (`0` = on foot, `1` = in vehicle; `dir+0x0298` = `CVehicle*`) |
| `ioKeyboardMouse` Staging / Keys | `0x0e063308` / `0x0e063108` | Engine-level `VK_*` buffer (`0x0e063540`, `slot[0]` in `g_Devices`); unused by PS5 `.meta` control maps |
| `InputStateTable` (SwissTable) | `0x0d7b3390` | Live table contains 30 DualSense-only entries (`0x3000..0x3013`, `0x4000..0x4009`) |
| `PROMPT_SRC1` / `PROMPT_SRC2` | `0x0d7b6674` / `0x0d7b6678` | Active prompt source (`0x00300f01` / `0x00301301`, `dev_idx=1`); PS5 UI has no PC icon atlas |

### Free Memory Used (Zero Conflicts)
* **Camera Code Cave:** `0x08f6a000 .. 0x08f6b000` (4 KiB all-zero `.text` padding; 178 bytes used). Completely disjoint from `VI-Patch` (`0x8f692e0..0x8f69fe7`).
* **Pad Hook Code Cave (`gyro`):** `0x08f6a200..0x08f6a334` (309 bytes, inside the same `0x08f6a000..0x08f6b000` padding).
* **Trigger-State Code Cave (`gyro`):** `0x08f6a340..0x08f6a37d` (62 bytes), hooked from `0x08412893` (see below).
* **Touchpad zone table (`gyro`, `TouchMap`):** `0x09ec8f00` (24 bytes) in the unused tail of the last rodata page (rodata ends `0x09ec8ec0`; no RIP-relative code refs and no stored pointers into `0x09ec8ec0..0x09ecc000`). Readable by the game (`R--`), written only by the payload via physical memory (retried until the page is present). **Not in `.text`** (execute-only).
* **Shared `.bss` State:**
  * `0x0e7c2100` (`RawAimState`, 48 bytes) & `0x0e7c2130` (`GyroPadState`, **44 bytes, must not grow**) — no RIP-relative xrefs, **but see caveat**.
  * **Caveat (found 2026-12-01):** `0x0e7c20a8..0x0e7c217b` is not a free gap. It is a `0xD4`-byte **fallback record**: code at `0x14f5210`, `0x1504e9f`, `0x1508617` indexes a table of `0xD4`-byte entries and uses `&0x0e7c20a8` when the index is `>= 0x6C` (`imul rcx,0xD4 ... cmp eax,0x6C; cmovb`). It ends exactly where the next global (`0x0e7c217c`) starts. Our state overlaps record offsets `0x58..0xB3`; that footprint has worked in practice, but **do not grow it**: a test build that also wrote record `+0xB4..+0xB7` (GyroPadState `+0x2c`) was suspected of a launch crash, but that crash was really the execute-only `.text` read (see "`.text` is EXECUTE-ONLY"). The record type has live arrays at `+0xB0`, `+0xB2`, `+0xB6`, `+0xBC` (e.g. `vpblendw ...[rdx+r15*4+0xB0]`, `lea r9,[rdx+0xB2]` around `0x14f55xx`). A static "free .bss" scan is not proof either: HANDOFF notes `0x0e7c2200` also crashed although no code references it (likely inside an address-taken struct). Put new data in bytes the working build already writes, or in read-only tables in the `.text` cave page.

### Verified `ScePadData` & `CPad::Update` (`0x084123fd`) Findings
* GTA VI reads `ScePadData` via `call 0x08f67390` (`scePadReadState@plt`) at `0x084123fd` (`e8 8e 4f b5 00`) with DualSense motion sensors already active:
  * `+0x00`: `buttons` (`uint32_t`), `+0x04`: `leftStick.x/y`, `+0x08`: `l2/r2`, `+0x4c`: `connected` (`uint8_t`)
  * `+0x0c`: `quat` (`float[4]`, unit quaternion)
  * `+0x1c`: `gravity / accel` (`float[3]`, ~1.0 G vector; `gravity[0]` = left/right tilt for steering)
  * `+0x28`: `gyro / angularVelocity` (`float[3]`, rad/s: `[0]` pitch, `[1]` yaw, `[2]` roll)
  * `+0x34`: `touchData.fingers` (`uint8_t`, 0..2 fingers on the touchpad); `+0x3c` / `+0x3e`: `touch[0].x` / `.y` (`uint16_t`)
  * Button bits: touchpad click `0x00100000` (full list in `PS5-KBM-Bridge/src/kbm_engine.h`)
* **Pad Hook Cave (`0x08f6a200`, 309 bytes, assembled with Iced; a tool check confirms no data address points into execute-only `.text` and every state write hits only bytes the v1.2 build wrote):** Preserves 16-byte stack alignment (`push rsi; push rdi; sub rsp, 8; call 0x8f67390; add rsp, 8; pop rdi; pop rsi`), uses integer-only registers (saves `rcx`/`rdx`/`rax`/`r8`, no XMM/YMM). On success + connected:
  1. **Touchpad zone remap** (only if `TouchMap.enabled`; otherwise no state writes at all): on a touchpad click, latches the zone (`x >= mid_x` → right, `y >= mid_y` → lower; 0 UL, 1 UR, 2 LL, 3 LR) into `GyroPadState+0x0a` (L2-analog slot; a latch outside 1..4 is ignored) for the whole press, clears the touchpad bit and ORs in `TouchMap.map[zone]`; `L2`/`R2` in the map also force analog `+0x08`/`+0x09` to `0xff`. A click without finger data is dropped for that frame; release clears the latch.
  2. Snapshots `GyroPadState` to `0x0e7c2130`: buttons (**after** remap), sticks, gravity x/y `+0x0c`, gyro `+0x18`, finger count `+0x29`; with zones **off** also L2/R2 `+0x0a` and gravity z `+0x14` (byte-for-byte the v1.2 writes), with zones **on** touch x/y at `+0x14` instead.
  3. Overrides `ScePadData.leftStick.x` when `steer_active != 0` and the physical left stick is centered (`104..152`).
* `TouchMap` (`0x09ec8f00`, 28 bytes): `+0x00 enabled u32`, `+0x04 mid_x u16`, `+0x06 mid_y u16`, `+0x08 map[4] u32`, `+0x18 r2_state i32` (-1 = off).
* `0x06f52802` (the other `scePadReadState` caller) only checks the `connected` byte; it is a connection poll, not gameplay input.

### DualSense Adaptive Trigger State (`scePadGetTriggerEffectState`)
* Pad imports (resolved via `DT_JMPREL`/`DT_SYMTAB`/`DT_STRTAB` in the dynlib segment, NIDs computed like `prospero-nid`): PLT `0x08f67380` `scePadOpen`, `0x08f67390` `scePadReadState`, `0x08f673a0` `scePadGetControllerInformation`, `0x08f673c0` `scePadClose`, `0x08f673d0` `scePadSetTriggerEffect`, `0x08f673e0` `scePadSetVibration`, `0x08f673f0` `scePadSetLightBar`, `0x08f67400` `scePadResetLightBar`, `0x08f67410` `scePadGetTriggerEffectState`.
* `CPad::Update` (`0x084123b0`, called for the 4 static pads `0x0e063630`, `0x0e063bf0`, `0x0e0641b0`, `0x0e064770`; stride `0x5c0`) calls `scePadGetTriggerEffectState(handle=[rbx+0x5b0], int32 state[2])` at `0x08412885` (result unused) and `0x08412893` (used). `state[0]` = L2, `state[1]` = R2; each is mapped through the table at `0x09e633c4` (`-1` → `8`, `0..7` unchanged) into `CPad+0x88` (L2) / `CPad+0x8c` (R2), previous frame in `+0x90` / `+0x94`. Player 1 R2 state: `0x0e0636bc`.
* **Why it matters:** with the gun lowered, GTA VI only hip-fires once the R2 adaptive trigger is pushed *through* its resistance wall (reported here), so an injected R2 (bit + analog `0xff`) alone does not fire; once the gun is "ready" it fires on the plain R2 value.
* **Trigger-state cave** (`0x08412893` `e8 78 4b b5 00` → `call 0x08f6a340`): calls the real function, then if `TouchMap.enabled`, a zone sent R2 this frame (`GyroPadState+0x0b`, set by the pad cave) and `TouchMap.r2_state` (`+0x18`) `!= -1`, writes `r2_state` into `state[1]`. The reported value is `5`, read on console from `CPad+0x8c` while holding the real R2 through the wall (Sony's numbering is not derivable statically).

### Player Weapon State (static RE, **not yet confirmed on console**)
Found by static analysis of `eboot.elf` (v01.002.001); verify with the gyro Web UI weapon readout before relying on it.
| Symbol / Role | RVA / Offset | Notes |
| --- | --- | --- |
| Local player ped | `[0x0ae76d70]` | Director caches it at `dir+0x928`; `dir+0xab2` = "player ped changed" flag |
| `camGameplayDirector` update | `0x01dcb910` | Weapon cache block `0x1dcbd6c..0x1dcc31c`; skipped while `dir+0x280 == 0` (vehicle) |
| Ped selected weapon hash | `[[ped+0x20]+0x260]` | Looked up by the director in the weapon-info list |
| `dir+0x0930` / `dir+0x0940` | — | Cached weapon-info pointer / its name hash (`0` if no match); previous values at `+0x938` / `+0x944` |
| Weapon-info `+0x1c` / `+0x2c` | — | Name hash / group hash (initializer `0x2cbda90` defaults the group to `GROUP_UNARMED`) |
| Hashes (GTA-V joaat, present as code immediates) | — | `WEAPON_UNARMED 0xA2719263`, `GROUP_MELEE 0xD49321D4`, `GROUP_UNARMED 0xA00FC1E4`; `WEAPON_FLASHLIGHT 0x8BB05FD7` (name assumed) |
| Entity components | `0x00011560`, `0x00396cc0` | ECS getters: `[entity+0x9c]` handle → component pool `[0xdcece68] + id*0x10` (base) / `+8` (stride) |
* Caveat: a second director lookup path (`0x1dcc8f3`) can store a wrapper entry at `+0x930`; the payload only trusts the group when `[info+0x1c] == [dir+0x940]`.

---

## 3. Hook Architecture, `RawAimState` & Cave Assembly

### `RawAimState` (`0x0e7c2100`)
```c
typedef struct {
    uint32_t magic;        /* +0x00: 0x52415736 ('RAW6') */
    uint32_t enabled;      /* +0x04: 1 = active, 0 = sync only */
    float    total_yaw;    /* +0x08: producer cumulative rad */
    float    total_pitch;  /* +0x0c: producer cumulative rad */
    float    last_yaw;     /* +0x10: consumer last applied */
    float    last_pitch;   /* +0x14: consumer last applied */
    uint32_t frame_hits;   /* +0x18: consumer increments every call */
    uint32_t reset_req;    /* +0x1c: producer increments to resync without delta */
    uint32_t last_reset;   /* +0x20: consumer ack */
    uint32_t last_time;    /* +0x24: g_camTimeMs of last delta sample */
    float    frame_dyaw;   /* +0x28: cached frame delta yaw (shared across blend cams) */
    float    frame_dpitch; /* +0x2c: cached frame delta pitch (shared across blend cams) */
} RawAimState;
```

### Register Contract at `0x04b97483 -> 0x04b97490`
* `rbx` points to the `camLookAroundHelper` instance:
  * `[rbx + 0x00]` (`float`): frame heading delta in radians (`+` left, `-` right).
  * `[rbx + 0x04]` (`float`): frame pitch delta in radians (`+` up, `-` down).
  * `[rbx + 0x3c0]` (`float`): stick magnitude (`1.0f` when mouse moved so `[rbx+0x90]` & `[rbx+0x94]` update natively).
* Multi-camera blend handling: during hipfire ↔ ADS (~0.5 s), both cameras update in the same frame (`g_camTimeMs`). Caching `frame_dyaw`/`frame_dpitch` keyed by `last_time == g_camTimeMs` ensures every camera updated in that frame receives the exact same delta.

### Cave Assembly (`0x08f6a000`, 178 bytes)
```asm
.intel_syntax noprefix
.global _start
.text
_start:
    vmovups xmm0, XMMWORD PTR [rbx + 0x30]
    vmulps  xmm0, xmm0, XMMWORD PTR [rbx]
    vmovups XMMWORD PTR [rbx], xmm0

    push rax
    lea rax, [rip + g_rawaim_state]
    inc dword ptr [rax + 0x18]

    cmp dword ptr [rax + 0x00], 0x52415736
    jne .Ldone

    cmp dword ptr [rax + 0x04], 0
    je .Lsync_only

    push rcx
    mov ecx, dword ptr [rax + 0x1c]
    cmp ecx, dword ptr [rax + 0x20]
    je .Lcheck_frame
    mov dword ptr [rax + 0x20], ecx
    vmovq xmm0, qword ptr [rax + 0x08]
    vmovq qword ptr [rax + 0x10], xmm0
    vxorps xmm0, xmm0, xmm0
    vmovq qword ptr [rax + 0x28], xmm0
    pop rcx
    jmp .Ldone

.Lsync_only:
    vmovq xmm0, qword ptr [rax + 0x08]
    vmovq qword ptr [rax + 0x10], xmm0
    vxorps xmm0, xmm0, xmm0
    vmovq qword ptr [rax + 0x28], xmm0
    jmp .Ldone

.Lcheck_frame:
    mov ecx, dword ptr [rip + g_camtime_ms]
    cmp ecx, dword ptr [rax + 0x24]
    je .Lreuse_frame
    mov dword ptr [rax + 0x24], ecx
    vmovq xmm0, qword ptr [rax + 0x08]
    vmovq xmm1, qword ptr [rax + 0x10]
    vsubps xmm2, xmm0, xmm1
    vmovq qword ptr [rax + 0x10], xmm0
    vmovq qword ptr [rax + 0x28], xmm2
    jmp .Lapply

.Lreuse_frame:
    vmovq xmm2, qword ptr [rax + 0x28]

.Lapply:
    vmovups xmm0, XMMWORD PTR [rbx]
    vaddps  xmm0, xmm0, xmm2
    vmovups XMMWORD PTR [rbx], xmm0
    vptest  xmm2, xmm2
    jz      .Lpop_rcx_done
    mov     dword ptr [rbx + 0x3c0], 0x3f800000

.Lpop_rcx_done:
    pop rcx
.Ldone:
    pop rax
    jmp g_hook_ret
```
Assemble & verify in WSL:
```bash
as cave.s -o cave.o && ld -Ttext=0x8f6a000 --oformat=binary \
  --defsym g_rawaim_state=0xe7c2100 --defsym g_camtime_ms=0xe799610 \
  --defsym g_hook_ret=0x4b97490 cave.o -o cave.bin
objdump -D -b binary -m i386:x86-64 -M intel --adjust-vma=0x8f6a000 cave.bin
```

---

## 4. `PS5-KBM-Bridge` Integration & Build Workflow

* **`PS5-KBM-Bridge/src/kbm_gta6_rawaim.c` / `.h`:**
  * Kernel/physical R/W via `proc_cr3` + direct-map `phys_rw` (`<ps5/kernel.h>`).
  * `gta6_rawaim_poll()`: attaches to `PPSA38500`, monitors `frame_hits` (`+0x18`) every 150 ms (`hook_live` detects active gameplay vs pause/menus), and reads `g_camGameplayDirector+0x0c1c` (`in_vehicle`).
  * `gta6_rawaim_auto_state()`: exposes `{in_vehicle, in_menu}` to `inject_thread`, which automatically switches `KbmEngine` between On-Foot, Vehicle (preserving `B` bike/air selection), and Menu/Map (`WASD` = Left Stick) while gating manual `F` mode-toggle (`KbmEngine.auto_layer`) to prevent desyncs.
  * `gta6_rawaim_update_active()`: enables raw aim iff attached, `hook_live`, `!pointer_mode`, `!mouse_dpad`, `!calib_active`, and `!l1_held` (`Tab` weapon wheel).
  * `gta6_rawaim_feed()`: runs on USB mouse HID reports (`on_report` in `kbm_bridge.c`) and writes `{total_yaw, total_pitch}` in one 8-byte `phys_rw`.
  * `inject_thread`: forces `pad.rightStick.x = 128; pad.rightStick.y = 128;` while raw aim is active.
  * `gta6_rawaim_shutdown()`: disables raw aim and restores the original 13 bytes at `0x4b97483` on `F12` exit.
* **Web UI (`PS5-KBM-Bridge/web/index.html`):** Branded `PS5 GTA VI Raw Aim · by soldsawn`, live `Raw Aim: Active (1:1) / Attached (paused/menu) / Waiting for GTA VI` badge & stat row, slider bypass + Auto-Layer note on the `gta6` profile, and a dynamic **PS5 Icon → Keyboard Reference** card updated for the active mode/bindings.

### Build Command (WSL Ubuntu-24.04)
Toolchain: `/opt/ps5-payload-sdk` (v0.50), `clang-21`, `lld-21`, `gcc`, `make`, `python3`, `git`, `unzip`.
```bash
cd PS5-KBM-Bridge
PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk KBM_SKIP_LAUNCHER=1 bash build_wsl.sh
cp out/etaHEN/payloads/ps5-kbm-bridge.elf ../ps5-kbm-bridge-rawaim.elf
```
*(Runs all host tests `test_kbm`, `test_usbfs`, `test_http.py`, `test_patch.py`, clones/overlays `Ghostcontrol`, and builds `ps5-kbm-bridge.elf`.)*

### Known Pitfalls (Do Not Repeat)
1. **Line endings:** Keep Unix LF on `build_wsl.sh` (`sed -i 's/\r$//' build_wsl.sh`).
2. **Dead leads:** `0x4c1a370` & `0x4c1f610` are inactive cameras (`hit=0`); `CPad+0x1d4/1d8` are calibration bounds, not live sticks.
3. **SDK extraction:** Extract `ps5-payload-sdk.zip` with `unzip` (never Python `zipfile`) to preserve symlinks.
4. **`.bss` & Stack Alignment:** `0x0e7c2200` overlaps an active GTA VI `.bss` struct (verified via RIP-relative scan: `0x0e7c20a8..0x0e7c217b` is the safe 0-xref gap). Any cave calling `scePadReadState` (`0x8f67390`) must keep `rsp % 16 == 0` at `call` (e.g., `push rsi; push rdi; sub rsp, 8`).

---

## 5. Roadmap / TODO

### Unreleased (gyro)
* **Touchpad gyro trigger:** a finger on the touchpad also enables gyro aim (`touch_aim`, default on). L2 and touch feed one accumulator (no double speed); the no-snap reset fires only on the combined off→on edge.
* **`l2_no_vehicle`** (default on): in vehicles L2 (brake/reverse) never enables gyro; touchpad only.
* **`l2_no_melee`** (default off, experimental): on foot, L2 enables gyro only when the director's cached weapon is a gun/flashlight (see *Player Weapon State*). Web UI shows live touch count, aim trigger, weapon hash, group and "gun out" for console verification.
* `ads_only = 0` ("always on") is treated as "L2 always held", so both L2 rules apply to it too.
* **Touchpad click zones** (`tp_remap`, default off): 4 quadrants, each sends up to 2 buttons (`tp_ul_a/b`, `tp_ur_a/b`, `tp_ll_a/b`, `tp_lr_a/b`, one button bit each) instead of the touchpad click; splits `tp_mid_x`/`tp_mid_y` (default `960`/`540`, assumes a ~1920x1080 touchpad; check with the Web UI's live finger x/y). Touch-aim is ignored while the touchpad is pressed down.
  * **One button shoot** (special zone action, `TP_ACT_SHOOT = 0x40000000` in the ini): first slot only, forces the second slot to None. The payload resolves it while building `TouchMap`: `R2` on foot, `R1` in vehicles (GTA VI Default scheme: `fire` = R2; `veh_fire`/`bike_fire`/`air_fire` = R1, per `gta6.json`). Re-synced when `g_camGameplayDirector+0x0c1c` flips (polled every 100 ms), so the pad cave needs no vehicle logic.
  * **Keep gyro on** (per zone, `tp_ul_keep`/`tp_ur_keep`/`tp_ll_keep`/`tp_lr_keep`, default off): by default a touchpad click pauses touch-aim (the press jolts the controller); a zone with this checked keeps touch-aim running while it is held, and an L1 sent by that zone does not trigger the weapon-wheel gyro pause. Payload-only logic (no cave change).
  * **Hip-fire fix for zone R2**: while a zone sends R2 the trigger-state cave reports R2 state `5` ("pushed through the wall", measured on console; `TP_R2_THROUGH_STATE`). See *DualSense Adaptive Trigger State*. Zone presses that don't send the touchpad click also hide the finger from the game (`touchData.fingers = 0`) so they look like a real button press.
* **`r2_aim`** (default off): holding R2 on foot is a third, independent gyro trigger (hip-fire). Not in vehicles (throttle); not affected by `l2_no_vehicle`/`l2_no_melee`; uses the buttons *after* the zone remap, so a zone "One button shoot" on foot counts too.
* **Gyro steering removed** (config `gyro_steer`/`steer_*`, Web UI section, payload logic). The pad cave still contains the steering override, but `steer_active` stays 0 (zeroed on attach, never set), so the verified cave bytes are unchanged.
  * **Web UI:** the three settings sections have Collapse/Expand buttons (state kept in the browser's `localStorage`).

### Released in `v1.2.0`
* **DualSense Direct 1:1 Gyro Aim & Vehicle Gyro Steering (`gyro/ps5_gta6_gyro.c`, `gyro/Makefile`):**
  * Standalone `ps5-gta6-gyro.elf` hooking `0x084123fd -> 0x08f6a200` (`GyroPadState` at `0x0e7c2130`) + `0x04b97483 -> 0x08f6a000` (`RawAimState` at `0x0e7c2100`).
  * Injects DualSense angular velocity directly into `camLookAroundHelper::Update` (Always-On or `L2` ADS-only) and steers vehicles via `leftStick.x` tilt when `g_camGameplayDirector+0x0c1c == 1`.
  * Live Web UI on port `8098` (`/api/state`, `/api/set`, `/api/stop`) with `/data/ps5-gta6-gyro.ini` persistence and `L1 + R1 + Options` (1.5s) clean unhook.
* **KBM Usability Fixes (`gta6.json`, `kbm_bridge.c`, `kbm_keys.c/.h`, `web/index.html`):**
  * Added **`Focus Mode (L3+R3)`** action bound to **`V`** (`layer: "both"`), keeping `Touchpad` (`M`) free for the Map.
  * Added **`F6` Pause / Resume Bridge** (and Web UI `/api/pause` button): resets the virtual DualSense to neutral, suspends injection, and pauses Raw Aim so a DualSense can be used temporarily (e.g., flying missions) and resumed with zero camera snap.
  * Added **`F7` Minigame / Stick Mode** (and Web UI `/api/stick` button): pauses Raw Aim (`Mouse = Right Stick`) and forces `WASD = Left Stick` for car hotwiring, pool aiming, fishing, and Chapter 1 pressure-washer (`L2+R2`); pressing `F7` again restores 1:1 Raw Aim and Auto-Layer.
  * Updated `gta6.json` tips and `README.md` with the in-game **Fishing Option 2** setting note.

### Released in `v1.1.0`
* **Live-Memory Auto-Layer (`kbm_gta6_rawaim.c`, `kbm_engine.c/.h`, `kbm_bridge.c`):**
  * Automatically switches between On-Foot (`0`), Vehicle (`1`, preserving manual `B` bike/aircraft choice), and Map/Pause Menu (`WASD = Left Stick` via `!hook_live`) using `g_camGameplayDirector+0x0c1c`. Manual `F` mode-toggle is gated via `KbmEngine.auto_layer` to prevent desyncs.
* **Dynamic PS5 Icon → Keyboard Reference Card (`web/index.html`):**
  * Shows live on-screen DualSense icon → keyboard key mappings for the active mode/bindings on `http://<PS5>:8099`.
* **Live PS5 Probes (`probe/probe_kbm.c`, `probe_kbm2.c`, `probe_kbm3.c`, `probe_veh.c`):**
  * Verified `ioKeyboardMouse` (`0x0e063540`) is live at engine level but PS5 `.meta` control maps only bind the 30 DualSense inputs in `InputStateTable` (`0x0d7b3390`), and PS5 UI has no PC icon atlas (`PROMPT_SRC1/2` `0x0d7b6674/78`).

### Next TODOs
0. **Open leads (reported by users, unverified):**
   * **`LPZ-Framegen` conflict:** game crashes at load when used together with this mod (suspected hook / code cave overlap). Compare its patched addresses against our caves (`0x08f6a000..0x08f6a37d`), trigger-state hook site (`0x08412893`), zone table (`0x09ec8f00..0x09ec8f17`), hook sites (`0x04b97483`, `0x084123fd`) and `.bss` (`0x0e7c2100..0x0e7c215b`).
   * **Right-stick float hook:** `CPad::Update` stores the processed right stick at `0x08412d39` (`vmovlps [rbx+0x38], xmm8`) and `0x08412ded` (`vmovlps [rbx+0x40], xmm2`); reported static address `0x0e063668`. Instructions are confirmed in `eboot.elf`, runtime address is not. Could replace the `F7` Stick Mode for minigames, but it is a rate (not a delta), so verify 1:1 feel with a read-only probe first.
1. **Extended Playtest Polish:**
   * Collect feedback from extended gameplay testing (foot/car/bike/air/map/weapon-wheel edge cases) and polish `gta6` bindings if needed.
2. **Gentle Vehicle Follow-Cam Auto-Center (GTA V PC-Style):**
   * Goal: soften high-speed auto-centering (`0x470e4a0` / `0x472e900` called at `0x4bd4bf4`) to feel like **GTA V PC** (light centering while driving, never fighting mouse look) rather than disabling it completely.
3. **Future GTA VI Patch Porting:**
   * Unpack new `eboot.bin` with `tools/unpack_fself.py`.
   * Search `.text` for `c5 f8 10 43 30 c5 f8 59 03 c5 f8 11 03` (`camLookAroundHelper::Update` hook site).
   * Verify `g_camTimeMs`, `g_camGameplayDirector+0x0c1c`, free `.text` cave, and free `.bss` slot, re-assemble cave with `--defsym`, and update `CAVE_BYTES` + RVAs in `kbm_gta6_rawaim.c`.
