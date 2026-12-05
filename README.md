# Vela

Vela is a self-contained boot menu for the **OnePlus Ace 5** (`giulia`,
SM8650, AA577 1264×2780 command-mode panel).  It replaces the stock Android
boot image with a small ARM64 shim that draws a menu on the already-running
ABL splash framebuffer and then hands off to Android or to a Mu-Silicium
UEFI payload.

Vela is derived from [kShimC](https://github.com/sunflower2333/kShimC)
(upstream `feature/2610`, commit `82ce6ea`) and keeps the same Manifest
boot protocol.  All hardware bring-up in this repository targets the Ace 5
only.

## Layout

```text
Vela/
├── build.sh                 # configure + build the shim
├── pack.sh                  # wrap the shim into an ABL boot image
├── CMakeLists.txt           # single-target freestanding build
├── assets/icons/            # menu icon sources (SVG)
├── config/                  # captured display/ABL provenance
├── include/                 # shim headers
│   ├── arm64/               #   ARM64 Image / ELF definitions
│   ├── asm/                 #   assembly helpers
│   └── ld/                  #   linker-script constants
├── src/
│   ├── boot/                # entry, relocation, MMU, PSCI, linker script
│   ├── core/                # Manifest parser, freestanding libc
│   ├── display/             # framebuffer API, SDE/DSI scanout + present
│   ├── input/               # QcomKeys state machine, FDT keys, PMIC arbiter
│   ├── menu/                # menu logic, drawing helpers, icon tables
│   ├── platform/            # FDT scanning, SPMI/PON resources
│   └── sensors/             # battery (ADC5 Gen3), RTC (PMK8350 + ATS)
├── third_party/
│   ├── CrDK/                # pinned submodule (header tree only)
│   ├── crdk-os/             # freestanding CrDK OSKAL shim
│   ├── crdk-patches/        # pinned CrDK revision + verified patches
│   └── libfdt/              # vendored flattened-device-tree library
└── tools/
    ├── build_image.py       # BaseImage + shim + Manifest + UEFI FD packer
    ├── crdk_prepare.py      # materialise patched CrDK headers
    ├── make_icons.py        # SVG -> ARGB icon tables
    └── rtc_offset.py        # read /persist/time/ats_2 (read-only)
```

There is no menuconfig, no LVGL and no libc dependency: `src/` is the whole
firmware, and the only submodule is the pinned CrDK header tree.

## Boot chain

```text
ABL (Linux boot protocol)
  -> packed Android boot image
       BaseImage = stock Android kernel
       +0x00 = BL <shim>, +0x04 = original b primary_entry
  -> Vela shim
       - Manifest validation and menu
       - Ace 5 SDE / DSI / DSI-INTF scanout setup
       - volume/power keys over the PMIC arbiter
       - battery and RTC indicators
       - built-in REBOOT / POWER OFF (PSCI)
  -> Android   (arm64_boot_linux(base, fdt, 4))
     or UEFI    (copy Mu-Silicium FD to 0xA7100000, arm64_boot_image)
```

## Build

Only the CrDK headers are needed at build time, and they are provided by a
pinned submodule:

```bash
git clone --recurse-submodules https://github.com/DianKuang0120/Vela.git
cd Vela
./build.sh
# produces build/vela.bin (4 MiB attached shim)
```

Requirements: `cmake`, `ninja` and an AArch64 cross GCC (`aarch64-linux-gnu-`).
`build.sh` selects the attached-Manifest target, `0x40200000` link address and
the 4 MiB runtime slot; `CrDK` is materialised at its pinned revision with the
patches in `third_party/crdk-patches/`.

## Pack the boot image

```bash
./pack.sh <stock-kernel-Image> <SILICIUM_UEFI.fd> 0 \
  "$(sudo python3 tools/rtc_offset.py)" 28800 0
# writes build/boot.img
```

The packer writes `boot.img`, `fake-kernel.bin` and `manifest.json` under
`build/`; set `OUT=/some/dir ./pack.sh ...` to override.  `--default-entry 0`
boots Android, `1` boots UEFI (entries are Android, UEFI, attached shim).

`tools/rtc_offset.py` only reads `/persist/time/ats_2` through `debugfs`
(`cat`, never `-w`); it never mounts or writes the persist partition.
`28800` is UTC+8 for the menu clock.

Extract the stock kernel from an existing boot image with:

```bash
unpack_bootimg --boot_img boot.img --out unpacked --format info
# use unpacked/kernel as --base-image
```

## Manifest layout

```text
BaseImage (stock Android kernel, image_size patched to the full runtime)
  +0x00  BL <shim offset>
  +0x04  b primary_entry               (untouched)
  +0x10  full packed runtime size
  +0x20  manifest_offset
  +0x28  manifest_size
  +0x30  shim_offset
[shim]        page-aligned, 4 MiB
[UEFI FD]     page-aligned, optional, copied to 0xA7100000 at runtime
[Manifest]    page-aligned
[trailer]     RTC offset, clock UTC offset, battery calibration
```

Selecting Android runs `arm64_boot_linux(base, fdt, 4)`; selecting UEFI
copies the FD to `0xA7100000`, disables the MMU and enters it.

## Verified device data (retail `fwdt.dtb`)

`fwdt.dtb` sha256 `3a6ae39a2014077f0a1a0024383216acb5c48bc0b1c853ae9ecb8d2489fe0758`.

- Display Reserved: `0xD5100000 + 0x02B00000` (also Mu-Silicium's
  `Display_Reserved` region and GOP framebuffer, 1264×2780×32).
- SDE (`qcom,sde-kms`) `mdp_phys`: `0x0AE00000 + 0x84000`.
- DSI ctrl: `0x0AE94000 + 0x1000`; DSI INTF (`mdp_intf_base`): `0x0AE36000`.
- SPMI arbiter: `core 0x0C400000`, `obsrvr 0x0C440000`, `chnls 0x0C500000`,
  `intr 0x0C4C0000`, `cnfg 0x0C42D000`, EE 0.
- PON: `pon_hlos@1300` (`reg-names "pon_hlos","pon_pbs"`, `#size-cells=0`),
  RT_STS `0x1310` on SID 0.
- PM8550 GPIOs: `pinctrl@8800` SID 1.

## Key mapping

| Physical | Descriptor | Read |
|---|---|---|
| Volume down | `gpio-keys` PM8550 GPIO6, active-low | SID1 `0x8D10` bit0 == 0 |
| Volume up | PON resin, active-low | SID0 `0x1310` bit6 == 0 |
| Power | PON pwrkey, active-low | SID0 `0x1310` bit7 == 0 |

The menu reuses the upstream `QcomKeys` state machine
(`QcomKeysBuildFromDeviceTree` → `QcomKeysInitEx` → `QcomKeysPoll`) with the
self-contained PMIC-arbiter reader (`src/input/pmic.c`) as the transport.
Volume down uses the PMIC GPIO descriptor; volume up and power use the PON
`RT_STS` register.  The retail giulia PON latches `RT_STS` low, so Vela
forces `ActiveLow = 1` for `QCOM_KEY_SOURCE_PON`.  The SPMI adapter accepts
both `"hlos"` and `"pon_hlos"` register names.

## Menu

The selectable Manifest entries (Android, UEFI) are followed by a Settings
screen and two built-in power actions:

| Item | Action |
|---|---|
| `SETTINGS` | Shows device information, changes the default boot entry and auto-boot timeout for this session, and provides display/button tests |
| `REBOOT` | PSCI `SYSTEM_RESET` (`0x84000009`) via `arm,psci-1.0` / `method = "smc"` |
| `POWER OFF` | PSCI `SYSTEM_OFF` (`0x84000008`) |

The menu opens on the default entry with a 3-second countdown (`3S`, updated
live).  Moving the highlight once cancels the countdown: the counter becomes
`PRESS POWER` and the menu waits for a confirmation.  Keys already held when
the menu appears are sampled only to settle debounce and their press edges
are discarded, so the button used to reach the menu cannot boot an entry.
Use volume up/down to highlight `SETTINGS`, then Power to open it. In Settings,
volume keys move between controls; Power cycles the default boot entry or the
timeout (`OFF`, 3, 5 or 10 seconds), starts the color-bar or button test, or
returns to the menu. Press Power on a test screen to return; the button test
uses two Power presses to exit. Boot-selection and timeout changes are
session-only and are not written to storage.

Polling is 10 ms with a two-sample debounce and no blocking delay after a
selection change, so rapid taps are preserved.  Holding volume down repeats
after 400 ms, then every 100 ms.  Volume up is PON resin, whose `RT_STS` is
latched on the retail DT; level-based repeat is unsafe there, so volume up
stays one step per press.

The top-right battery indicator reads PM8550B `VBAT_SNS` through the PMK8550
ADC5 Gen3 block.  The percentage is a voltage curve, not the ADSP fuel gauge,
so it is approximate.  The ADC block uses the mainline absolute-calibration
`DIG_PARAM` (`0x28`, 1360-sample decimation); `--battery-mv-offset` is kept
for per-unit calibration and defaults to 0.

The top-left clock follows TWRP/OrangeFox: `/persist/time/ats_2` contains a
little-endian 64-bit millisecond offset, and

```text
unix_time = PMK8350_RTC_raw + ats_offset_ms / 1000
```

The offset is read once at pack time by `tools/rtc_offset.py` and embedded in
the trailer after the Manifest, together with the display timezone.  The menu
advances the clock from the boot-time RTC read and redraws the minute when it
changes.  The persist and misc partitions are never mounted read-write.

**EDL is deliberately not offered.**  The retail `fwdt.dtb` has no
`qcom,pshold` and no `qcom,msm-imem-emergency_download_mode` /
`...-download_mode` node, so there is no verified PS_HOLD or IMEM cookie
route.  Adding one would require guessing addresses, which this project does
not do.

## Display / UEFI handoff

Mu-Silicium's giulia platform uses `SimpleFbDxe` only
(`USE_CUSTOM_DISPLAY_DRIVER=0`); it does not reinitialize the SDE/DSI.  It
draws into the hardcoded `Display_Reserved` region at `0xD5100000`.

Therefore Vela:

- leaves scanout running and only issues `CTL_FLUSH` after the first frame,
  so UEFI framebuffer writes are visible without waiting for Linux;
- repaints only the two rows whose highlight changed and the countdown
  rectangle, limiting cache maintenance to those rectangles; the countdown
  updates once per second with a `CTL_FLUSH`, because the command-mode panel
  does not advance on pixel writes alone;
- maps the splash surface Normal-NC and the SDE/DSI/SPMI windows Device before
  any pixel or MMIO access;
- saves the ABL splash frame and the original SSPP fetch format before
  drawing.  Selecting Android fades the menu out, restores that frame and
  fetch format, and flushes the CTL, so the stock OnePlus picture is shown
  during the handoff instead of the Vela menu.  The saved copy lives in the
  tail of the display reservation; only the scanned pixel plane is cleared,
  preserving the UBWC metadata plane;
- disables the MMU immediately before handing off to Android or UEFI.

## Safety

- Device testing used `fastboot boot` only; no partition was flashed.
- Power-cycle restores the unchanged normal boot chain.
- All firmware outputs are written under `build/` and are not committed.

## Credits

Vela builds on **kShimC** by sunflower2333 and the `QcomKeys` / CrDK work it
carries.  See `LICENSE` for the GPL-3.0 terms.
