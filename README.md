# My note

- Add customization for touchpad click. It can be used for thing such as Focus button, First person toggle, etc
- Add One button shoot: The idea is that this action will be the shoot button regardless if you are on foot or vehicle. I like pressing the touchpad for shooting as it is less tiring than R2 adaptive trigger.

# PS5 GTA VI — Raw Mouse & Keyboard + Direct DualSense Gyro Aim (`PPSA38500`)

**By [`soldsawn`](https://github.com/soldsawn)** · Built on [`PS5-KBM-Bridge`](https://github.com/coru182/PS5-KBM-Bridge)

### Original readme below

Play **Grand Theft Auto VI (`PPSA38500`, `v01.002.001`)** on jailbroken PS5 with:
1. **`ps5-kbm-bridge-rawaim.elf`** — **True 1:1 raw mouse aim** (no right-stick emulation), full keyboard controls, and automatic on-foot / vehicle / menu switching.
2. **`ps5-gta6-gyro.elf`** — **Direct 1:1 DualSense Gyro Aim** (injected straight into GTA VI's camera).

Instead of emulating a right analog stick (which suffers from Rockstar's deadzone, acceleration ramp-up, and turn-speed cap), both payloads inject deltas directly in radians into GTA VI's live camera update.

---

## Features

* **True 1:1 Raw Input:** Zero deadzone, zero stick acceleration, zero turn-speed cap in hipfire, weapon ADS, and vehicle cameras.
* **Smooth Hipfire ↔ ADS Blending:** Shares the per-frame delta across blended cameras using the engine's camera timestamp (`0xe799610`) so entering or exiting ADS never stalls.
* **No Walking Auto-Centering:** Injects directly into `camLookAroundHelper::Update` (`0x4b97483`) and signals look-around activity (`[rbx+0x3c0]`), so walking, ADS, and first-person follow-cam timers stay natively suppressed.
* **Live-Memory Auto-Layer Switching:** Automatically switches between **On-Foot**, **Vehicle** (preserving manual **`B`** bike/aircraft mode), and **Pause/Map Menu** (`WASD` = Left Stick) directly from GTA VI memory (`g_camGameplayDirector+0x0c1c`) without needing to press `F` (manual `F` mode-toggle is gated while auto-layer is active to prevent desyncs).
* **Smart Mode Switching:**
  * Holding **`Tab` (`L1`)** temporarily hands control back to the virtual right stick for the weapon wheel.
  * Pressing **`F6` (Pause / Resume Bridge)** temporarily suspends KB+M injection (resetting all virtual buttons/sticks to neutral) and pauses Raw Aim so you can pick up a physical DualSense (e.g., for flying missions) without stopping the payload; press **`F6`** again to resume cleanly with zero camera snap.
  * Pressing **`F7` (Minigame / Stick Mode)** temporarily pauses Raw Aim and switches to virtual sticks (`Mouse` = Right Stick, `WASD` = Left Stick) for **car hotwiring**, **pool aiming**, **fishing** (set Fishing controls to **Option 2** in GTA VI Settings), and **Chapter 1 pressure-washer (`L2+R2`)**. Press **`F7`** again to return to 1:1 Raw Aim and Auto-Layer.
  * **`V`** is bound to **Focus Mode (`L3+R3`)** so **`M` (`Touchpad`)** stays free for the Map.
  * **`F11` (Pointer / Settings mode)** or opening the pause menu automatically pauses raw aim and resyncs cleanly on return with zero camera jump.
  * **`F12`** cleanly restores the original 13 bytes in GTA VI memory before exiting.
* **`VI-Patch` Compatible:** Uses code cave `0x8f6a000` and `.bss` `0xe7c2100`, completely disjoint from [`VI-Patch`](https://github.com/ZiZc3/VI-Patch) (`0x8f692e0..0x8f69fe7`).
* **Live Web UI (`http://<PS5-IP>:8099` / `F11`):** Shows live `Raw Aim` status (`Active / Attached / Waiting`), a dynamic **PS5 Icon → Keyboard Reference** card for the active mode/bindings, and adjusts **Sensitivity**, **Vertical (% of X)**, **Aiming sensitivity (ADS)**, and **Invert vertical axis** in real time.

---

## Requirements

* Jailbroken PS5 with `elfldr` (port `9021`) or etaHEN payload loader
* **Grand Theft Auto VI (`PPSA38500` v01.002.001)**
* USB Keyboard + USB Mouse connected to the PS5
* Physical DualSense turned **OFF** (so GTA VI listens to the virtual DualSense created by the bridge)

---

## Quick Usage (PS5)

1. Turn off your physical DualSense controller.
2. Send `ps5-kbm-bridge-rawaim.elf` to your PS5 via `elfldr` (port `9021`).
3. Press any key on the keyboard and move the mouse until you see **`DualSense active`** on screen.
4. Launch or switch to **GTA VI (`PPSA38500`)** — raw mouse aim attaches automatically.
5. Open `http://<PS5-IP>:8099` in a browser (or press **`F11`**) to customize keybinds and mouse sensitivity.
6. Press **`F12`** at any time to cleanly unhook GTA VI and stop the payload.

---

## DualSense Direct Gyro Aim (`ps5-gta6-gyro.elf`)

For DualSense controller players, `ps5-gta6-gyro.elf` provides:
* **1:1 Direct Camera Gyro Aim:** Injects DualSense angular velocity directly into GTA VI's camera (`camLookAroundHelper::Update`) with zero right-stick emulation (Always-On or `L2` ADS-only).
* **Touchpad Gyro Trigger:** Resting a finger on the touchpad also enables gyro aim (works together with `L2`, never at double speed). Optional in the Web UI.
* **Smarter `L2`:** *Disable L2 gyro aim when driving* (on by default) keeps `L2` as brake/reverse in vehicles, so use the touchpad to aim from a vehicle. *Disable L2 gyro aim when unarmed / melee* (experimental, off by default) only lets `L2` enable gyro with a gun or flashlight out; the Web UI shows the detected weapon so you can check it.
* **Touchpad Click Zones (optional):** Split the touchpad into 4 quarters; clicking each quarter sends up to 2 buttons of your choice (e.g. upper-left = Map, lower-right = L3+R3). The special **One button shoot** action fires your gun with one binding: R2 on foot, R1 in vehicles. Tick **Keep gyro on** on a zone to keep touch-aim running while you click it. "One button shoot" also fires with the gun lowered (it reports the R2 adaptive trigger as pushed through its resistance). Set them up in the Web UI, which also shows your live finger position and the pressed zone.
* **Hip-fire on `R2` (optional):** *Enable on R2* turns gyro on while you hold `R2` on foot (independent of the `L2` and touchpad options; never in vehicles, where `R2` is the throttle).
* **Live Web UI (`http://<PS5-IP>:8098`):** Adjust Gyro Aim sensitivity, vertical ratio, yaw axis (Yaw / Roll / Combined), deadzone, axis inversion and the touchpad click zones in real time (saved to `/data/ps5-gta6-gyro.ini`).
* **Clean Exit:** Hold **`L1 + R1 + Options`** for 1.5 seconds (or click **Stop & Unhook** in the Web UI) to restore GTA VI's original bytes.

---

## Building from Source (WSL / Ubuntu)

Prerequisites: `clang`, `lld`, `gcc`, `make`, `python3`, `git`, `unzip`, and [`ps5-payload-sdk`](https://github.com/ps5-payload-dev/sdk) installed at `/opt/ps5-payload-sdk`.

```bash
# Mouse & Keyboard Bridge
cd PS5-KBM-Bridge
PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk KBM_SKIP_LAUNCHER=1 bash build_wsl.sh

# DualSense Gyro Aim
cd ../gyro
PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk make clean all
```

The compiled ELFs are written to `PS5-KBM-Bridge/out/etaHEN/payloads/ps5-kbm-bridge.elf` and `gyro/ps5-gta6-gyro.elf`.

**Windows (gyro only, no WSL):** install LLVM (`winget install LLVM.LLVM`), unzip the [ps5-payload-sdk v0.50 release](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.50), then run:

```powershell
powershell -ExecutionPolicy Bypass -File gyro\build_win.ps1 -Sdk C:/path/to/ps5-payload-sdk
```

---

## Repository Layout

* `PS5-KBM-Bridge/src/kbm_gta6_rawaim.c` / `.h` — Kernel/physical R/W attachment, code cave installer, lock-free delta producer, live-memory auto-layer detection, and clean unhook.
* `PS5-KBM-Bridge/src/kbm_bridge.c` — Integrates raw mouse feeding on USB HID reports, centers virtual `rx/ry` when raw aim is active, and applies auto-layer switching.
* `gyro/` — Standalone DualSense Direct 1:1 Gyro Aim payload (`ps5_gta6_gyro.c`, `Makefile`).
* `probe/` — Lightweight read-only PS5 memory probes (`probe.c`, `probe_kbm*.c`, `probe_veh.c`) used during reverse engineering.
* `tools/unpack_fself.py` — Helper to unpack decrypted fSELF `eboot.bin` into an ELF for offline analysis.
* `HANDOFF.md` — Full reverse-engineering notes, RVAs, memory layout, and cave disassembly for future updates.

---

## Credits & License

* GTA VI Raw Aim reverse engineering, code cave & integration by [`soldsawn`](https://github.com/soldsawn).
* Built on [`PS5-KBM-Bridge`](https://github.com/coru182/PS5-KBM-Bridge) by `coru182` and [`Ghostcontrol`](https://github.com/srbraboo/Ghostcontrol-PS5-USB-Controller-Patcher) by `srbraboo` (**GPL-3.0-or-later**).
* `proc_cr3` / `phys_rw` approach inspired by [`VI-Patch`](https://github.com/ZiZc3/VI-Patch).
