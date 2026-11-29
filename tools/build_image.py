#!/usr/bin/env python3
"""Build an ABL fake-kernel boot image using the Vela attached-shim Manifest.

This is the same layout the project's patcher produces for a normal ARM64 Linux
Image:

    BaseImage (original Android/Linux Image, offset 0 rewritten with BL shim)
      + attached Vela shim
      + optional FreeExec payload (Mu-Silicium UEFI FD, copied at runtime)
      + Manifest

The BaseImage ARM64 Image header is used as the Manifest carrier:

    +0x00  BL <shim>                 (replaces the harmless EFI/MZ code0 nop)
    +0x04  b primary_entry           (untouched; Linux re-entry point)
    +0x10  image_size                (untouched)
    +0x20  manifest_offset           (relative to BaseImage)
    +0x28  manifest_size
    +0x30  shim_offset               (relative to BaseImage)

Vela entered through BL derives BaseImage from LR (= BaseImage + 4) and reads
those fields, exactly like src/boot/startup.S expects.  Selecting the base
image runs arm64_boot_linux(BaseImage, fdt, 4), so control returns to +0x04.

Only files under --out are written.  No device or boot partition is touched.
"""

import argparse
import hashlib
import json
import struct
import subprocess
import shutil
from pathlib import Path

MANIFEST_MAGIC = 0x464D504B  # 'KPMF'
MANIFEST_VERSION = (0, 1)
MANIFEST_HEADER_SIZE = 60
MANIFEST_ENTRY_SIZE = 56
MANIFEST_ENTRY_ALIGNMENT = 4

MF_ENTRY_TYPE_LINUX = 1
MF_ENTRY_TYPE_FREE_EXEC = 2
MF_ENTRY_TYPE_SHIM = 3

MF_ENTRY_FLAG_BASE_IMAGE = 1 << 0
MF_ENTRY_FLAG_COPY = 1 << 1
MF_ENTRY_FLAG_EXECUTABLE = 1 << 2

UEFI_FD_BASE = 0xA7100000
UEFI_FD_SIZE = 0x300000
RUNTIME_BASE = 0xA8000000  # ABL Kernel reservation on giulia/Ace 5


def align_up(value, alignment):
    return (value + alignment - 1) & ~(alignment - 1)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def arm64_branch(word):
    return (word & 0xFC000000) == 0x14000000


def bl_encoding(offset):
    if offset & 3:
        raise SystemExit(f"shim offset {offset:#x} is not 4-byte aligned")
    imm = offset >> 2
    if not -(1 << 25) <= imm < (1 << 25):
        raise SystemExit(f"shim offset {offset:#x} is outside BL range")
    return 0x94000000 | (imm & 0x3FFFFFF)


def patch_kernel_entry(image, shim_offset):
    """Mirror the project packer's patch_kernel_entry().

    A normal non-EFI Image has the entry branch at +0x00 and a non-branch at
    +0x04, so the branch is relocated to +0x04 (immediate adjusted by one word).
    An EFI-stub Image already has the branch at +0x04; +0x00 is the harmless
    "MZ" instruction, so only the BL is written and +0x04 is left untouched.
    """
    first = struct.unpack_from("<I", image, 0)[0]
    second = struct.unpack_from("<I", image, 4)[0]
    if arm64_branch(first) and not arm64_branch(second):
        struct.pack_into("<I", image, 4,
                         0x14000000 | ((first - 1) & 0x03FFFFFF))
    elif not arm64_branch(second):
        raise SystemExit("base image has no supported entry branch")
    struct.pack_into("<I", image, 0, bl_encoding(shim_offset))


def record(offset, size, entry_type, flags, load_address, entry_offset,
           dtb_entry, alignment, copy_size_max, name):
    name_bytes = name.encode("ascii")
    if not name_bytes:
        raise SystemExit("manifest entry name must not be empty")
    if any(c < 0x20 or c == 0x7F or c == 0x3B for c in name_bytes):
        raise SystemExit(f"manifest entry name has an invalid byte: {name!r}")
    # MANIFEST_ENTRY is packed: u64 u64 u32 u32 u64 u32 u32 u32 u64 u32.
    fixed = struct.pack("<QQIIQIII", offset, size, entry_type, flags,
                        load_address, entry_offset, dtb_entry, alignment)
    fixed += struct.pack("<Q", copy_size_max)
    fixed += struct.pack("<I", len(name_bytes))
    assert len(fixed) == MANIFEST_ENTRY_SIZE, len(fixed)
    blob = fixed + name_bytes
    return blob + b"\0" * (align_up(len(blob), MANIFEST_ENTRY_ALIGNMENT) - len(blob))


def build_manifest(base_image, shim, fd, default_entry, timeout_ms):
    entries = []

    entries.append(record(
        0, len(base_image), MF_ENTRY_TYPE_LINUX,
        MF_ENTRY_FLAG_BASE_IMAGE | MF_ENTRY_FLAG_EXECUTABLE,
        0, 0, 0, 12, 0, "Android"))

    if fd is not None:
        entries.append(record(
            fd["offset"], len(fd["data"]), MF_ENTRY_TYPE_FREE_EXEC,
            MF_ENTRY_FLAG_COPY | MF_ENTRY_FLAG_EXECUTABLE,
            UEFI_FD_BASE, 0, 0, 12, len(fd["data"]),
            "UEFI (Mu-Silicium)"))

    entries.append(record(
        shim["offset"], len(shim["data"]), MF_ENTRY_TYPE_SHIM,
        MF_ENTRY_FLAG_EXECUTABLE, 0, 0, 0, 12, 0, "Vela"))

    header = struct.pack("<IHHIII", MANIFEST_MAGIC, MANIFEST_VERSION[0],
                         MANIFEST_VERSION[1], len(entries), default_entry,
                         timeout_ms)
    # Mirror the project packer: record the pre-patch BaseImage header values.
    header += struct.pack(
        "<QQQQQ", struct.unpack_from("<Q", base_image, 0)[0],
        struct.unpack_from("<Q", base_image, 0x10)[0],
        struct.unpack_from("<Q", base_image, 0x20)[0],
        struct.unpack_from("<Q", base_image, 0x28)[0],
        struct.unpack_from("<Q", base_image, 0x30)[0])
    assert len(header) == MANIFEST_HEADER_SIZE, len(header)
    return header + b"".join(entries)


def validate(blob, base_image, shim, fd, manifest, default_entry):
    errors = []
    image_size = struct.unpack_from("<Q", blob, 0x10)[0]
    if image_size != len(blob):
        errors.append("patched image_size does not equal the packed size")
    if blob[0x38:0x3C] != b"ARM\x64":
        errors.append("base image has no ARM64 magic at 0x38")
    if not arm64_branch(struct.unpack_from("<I", blob, 4)[0]):
        errors.append("patched base image +0x04 is not a branch")
    if struct.unpack_from("<I", blob, 0)[0] != bl_encoding(shim["offset"]):
        errors.append("base image +0x00 BL does not target the shim")
    if struct.unpack_from("<Q", blob, 0x20)[0] != shim["manifest_offset"]:
        errors.append("base image +0x20 manifest offset mismatch")
    if struct.unpack_from("<Q", blob, 0x28)[0] != len(manifest):
        errors.append("base image +0x28 manifest size mismatch")
    if struct.unpack_from("<Q", blob, 0x30)[0] != shim["offset"]:
        errors.append("base image +0x30 shim offset mismatch")

    m = manifest
    magic, major, minor, count, default, _timeout = struct.unpack_from(
        "<IHHIII", m, 0)
    if magic != MANIFEST_MAGIC or (major, minor) != MANIFEST_VERSION:
        errors.append("manifest magic/version wrong")
    if count < 2 or default >= count:
        errors.append("manifest entry count/default invalid")

    cursor = MANIFEST_HEADER_SIZE
    parsed = []
    for _ in range(count):
        off, size, entry_type, flags, load, entry_off, dtb, alignment = \
            struct.unpack_from("<QQIIQIII", m, cursor)
        copy_max = struct.unpack_from("<Q", m, cursor + 44)[0]
        name_len = struct.unpack_from("<I", m, cursor + 52)[0]
        name = m[cursor + 56:cursor + 56 + name_len].decode("ascii", "replace")
        parsed.append((off, size, entry_type, flags, load, entry_off,
                       dtb, alignment, copy_max, name))
        cursor += align_up(MANIFEST_ENTRY_SIZE + name_len,
                           MANIFEST_ENTRY_ALIGNMENT)
    if cursor != len(m):
        errors.append("manifest does not end exactly at its declared size")

    manifest_offset = shim["manifest_offset"]
    executable_types = (MF_ENTRY_TYPE_LINUX, MF_ENTRY_TYPE_FREE_EXEC,
                        MF_ENTRY_TYPE_SHIM)
    for index, (off, size, entry_type, flags, load, entry_off, dtb,
                alignment, copy_max, name) in enumerate(parsed):
        executable = bool(flags & MF_ENTRY_FLAG_EXECUTABLE)
        copy_image = bool(flags & MF_ENTRY_FLAG_COPY)
        has_dtb = bool(flags & (1 << 3))
        allowed = ((MF_ENTRY_FLAG_BASE_IMAGE | MF_ENTRY_FLAG_EXECUTABLE |
                    (1 << 3)) if index == 0 else
                   (MF_ENTRY_FLAG_COPY | MF_ENTRY_FLAG_EXECUTABLE |
                    (1 << 3) | (1 << 4)))
        if flags & ~allowed:
            errors.append(f"entry {name!r} has disallowed flags {flags:#x}")
        if executable != (entry_type in executable_types):
            errors.append(f"entry {name!r} executable flag/type mismatch")
        if off > manifest_offset or size > manifest_offset - off:
            errors.append(f"entry {name!r} overruns the manifest")
        if not 2 <= alignment <= 21:
            errors.append(f"entry {name!r} alignment shift invalid")
        if executable and (entry_off > size or size - entry_off < 4 or
                           entry_off & 3):
            errors.append(f"entry {name!r} entry_offset invalid")
        if not has_dtb and dtb != 0:
            errors.append(f"entry {name!r} has a stray DTB reference")
        if not executable and (copy_image or entry_off != 0 or has_dtb):
            errors.append(f"entry {name!r} non-executable layout invalid")
        if copy_image:
            if (not executable or load == 0 or load & 3 or copy_max == 0 or
                    size > copy_max or load > (1 << 64) - 1 - size):
                errors.append(f"entry {name!r} copy layout invalid")
            packed_end = RUNTIME_BASE + image_size
            if load < packed_end and load + size > RUNTIME_BASE:
                errors.append(f"entry {name!r} copy overlaps the runtime image")
        elif load != 0 or copy_max != 0:
            errors.append(f"entry {name!r} non-copy load/copy_max invalid")

    base_entry = parsed[0]
    if base_entry[0] != 0 or base_entry[2] != MF_ENTRY_TYPE_LINUX or \
            (base_entry[3] & (MF_ENTRY_FLAG_BASE_IMAGE |
                              MF_ENTRY_FLAG_EXECUTABLE)) != \
            (MF_ENTRY_FLAG_BASE_IMAGE | MF_ENTRY_FLAG_EXECUTABLE):
        errors.append("first entry is not the Linux base image at offset 0")
    last = parsed[-1]
    if (last[2] != MF_ENTRY_TYPE_SHIM or last[3] != MF_ENTRY_FLAG_EXECUTABLE
            or last[0] != shim["offset"] or last[1] == 0 or last[5] != 0):
        errors.append("last manifest entry is not the attached shim")
    if default == len(parsed) - 1 or not (parsed[default][3] &
                                          MF_ENTRY_FLAG_EXECUTABLE):
        errors.append("default entry is not a selectable executable entry")

    if fd is not None:
        uefi = parsed[1] if len(parsed) > 2 else None
        if not uefi or uefi[2] != MF_ENTRY_TYPE_FREE_EXEC:
            errors.append("UEFI FreeExec entry missing")
        else:
            if uefi[0] != fd["offset"] or uefi[1] != UEFI_FD_SIZE:
                errors.append("UEFI FreeExec entry offset/size wrong")
            if uefi[4] != UEFI_FD_BASE or uefi[8] < uefi[1]:
                errors.append("UEFI FreeExec copy destination wrong")
            packed_end = RUNTIME_BASE + image_size
            if uefi[4] < packed_end and uefi[4] + uefi[1] > RUNTIME_BASE:
                errors.append("UEFI copy destination overlaps the runtime image")

    return errors, parsed


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base-image", type=Path, required=True,
                        help="Original ARM64 Linux Image (Android kernel)")
    parser.add_argument("--shim", type=Path, required=True,
                        help="Vela shim built by build.sh")
    parser.add_argument("--uefi-fd", type=Path,
                        help="Optional Mu-Silicium UEFI FD (0x300000 bytes)")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--default-entry", type=int, default=0)
    parser.add_argument("--timeout-ms", type=int, default=3000)
    parser.add_argument("--rtc-offset-ms", type=int, default=0,
                        help="ATS offset (ms) from /persist/time/ats_2")
    parser.add_argument("--clock-utc-offset-seconds", type=int,
                        default=8 * 3600,
                        help="Timezone offset used by the boot-menu clock")
    parser.add_argument("--battery-mv-offset", type=int, default=0,
                        help="Calibration added to the VADC battery voltage")
    parser.add_argument("--os-version", default="14.0.0")
    parser.add_argument("--os-patch-level", default="2026-06")
    args = parser.parse_args()

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    base = args.base_image.resolve().read_bytes()
    shim = args.shim.resolve().read_bytes()
    if len(base) < 0x40 or base[0x38:0x3C] != b"ARM\x64":
        raise SystemExit("base image is not an ARM64 Image")
    if not (arm64_branch(struct.unpack_from("<I", base, 0)[0]) or
            arm64_branch(struct.unpack_from("<I", base, 4)[0])):
        raise SystemExit("base image has no supported entry branch at +0x00/+0x04")
    image_size = struct.unpack_from("<Q", base, 0x10)[0]
    if image_size == 0:
        raise SystemExit("base image image_size is zero")

    if len(shim) < 0x40 or shim[0x38:0x3C] != b"ARM\x64":
        raise SystemExit("shim is not an ARM64 Image")
    if not arm64_branch(struct.unpack_from("<I", shim, 0)[0]):
        raise SystemExit("shim does not start with a branch")

    fd_data = None
    if args.uefi_fd:
        fd_data = args.uefi_fd.resolve().read_bytes()
        if len(fd_data) != UEFI_FD_SIZE or fd_data[40:44] != b"_FVH":
            raise SystemExit("UEFI FD must be 0x300000 bytes with an FV signature")

    # Keep attached payloads clear of the kernel's image_size (which covers BSS
    # beyond the file) so the kernel's own boot never overlaps them.
    shim_offset = align_up(max(len(base), image_size), 0x1000)
    fd_offset = align_up(shim_offset + len(shim), 0x1000) if fd_data else None
    manifest_offset = align_up(
        (fd_offset + len(fd_data)) if fd_data else (shim_offset + len(shim)),
        0x1000)

    shim_info = {"data": shim, "offset": shim_offset, "manifest_offset": manifest_offset}
    fd_info = ({"data": fd_data, "offset": fd_offset} if fd_data else None)
    manifest = build_manifest(base, shim_info, fd_info, args.default_entry,
                              args.timeout_ms)

    padded_base = bytearray(base)
    patch_kernel_entry(padded_base, shim_offset)
    struct.pack_into("<Q", padded_base, 0x20, manifest_offset)
    struct.pack_into("<Q", padded_base, 0x28, len(manifest))
    struct.pack_into("<Q", padded_base, 0x30, shim_offset)

    blob = bytearray()
    blob += padded_base
    blob += b"\0" * (shim_offset - len(blob))
    blob += shim
    if fd_data is not None:
        blob += b"\0" * (fd_offset - len(blob))
        blob += fd_data
    blob += b"\0" * (manifest_offset - len(blob))
    blob += manifest
    # Display trailer: ATS offset (u64 ms), display timezone (i32 s),
    # reserved (u32).  It sits after the Manifest so the manifest ABI and
    # existing entry validation stay unchanged.
    blob += struct.pack("<Qii", args.rtc_offset_ms,
                        args.clock_utc_offset_seconds,
                        args.battery_mv_offset)

    # The project packer sets the BaseImage header image_size to the whole
    # packed runtime so the runtime's overlap checks and the bootloader agree
    # on the image extent.  boot header kernel_size matches this exactly.
    struct.pack_into("<Q", blob, 0x10, len(blob))

    # Only the documented carrier fields may change: code0 (BL), image_size,
    # manifest offset/size and shim offset.  The Linux entry branch at +0x04,
    # the flags and the ARM64 magic must stay byte-identical.
    if (blob[8:0x10] != base[8:0x10] or blob[0x18:0x20] != base[0x18:0x20]
            or blob[0x38:0x40] != base[0x38:0x40]):
        raise SystemExit("base image header changed unexpectedly")
    if not arm64_branch(struct.unpack_from("<I", blob, 4)[0]):
        raise SystemExit("patched base image +0x04 is not a branch")
    if struct.unpack_from("<Q", blob, 0x10)[0] != len(blob):
        raise SystemExit("base image image_size does not cover the runtime")

    errors, parsed = validate(bytes(blob), base, shim_info, fd_info, manifest,
                              args.default_entry)
    if errors:
        raise SystemExit("manifest self-check failed:\n  " + "\n  ".join(errors))

    kernel_path = out / "fake-kernel.bin"
    kernel_path.write_bytes(blob)
    empty = out / "empty-ramdisk"
    empty.write_bytes(b"")
    boot = out / "boot.img"
    subprocess.run([
        shutil.which("mkbootimg") or "mkbootimg",
        "--header_version", "4",
        "--os_version", args.os_version,
        "--os_patch_level", args.os_patch_level,
        "--kernel", str(kernel_path),
        "--ramdisk", str(empty),
        "--output", str(boot),
    ], check=True)

    unpacked = out / "unpacked"
    shutil.rmtree(unpacked, ignore_errors=True)
    info = subprocess.check_output([
        shutil.which("unpack_bootimg") or "unpack_bootimg",
        "--boot_img", str(boot), "--out", str(unpacked), "--format", "info",
    ], text=True)
    packed = (unpacked / "kernel").read_bytes()
    if packed != bytes(blob):
        raise SystemExit("packed boot image kernel differs from generated blob")

    summary = {
        "target": "OnePlus Ace 5 / giulia / SM8650",
        "mode": "Vela attached-shim Manifest",
        "runtime_base": hex(RUNTIME_BASE),
        "base_image": {
            "bytes": len(base),
            "sha256": sha256(base),
            "image_size": hex(image_size),
            "code1": hex(struct.unpack_from("<I", base, 4)[0]),
            "entry_offset": 4,
            "note": "arm64_boot_linux(base, fdt, 4) returns to the untouched b primary_entry",
        },
        "shim": {
            "bytes": len(shim),
            "sha256": sha256(shim),
            "offset": hex(shim_offset),
            "runtime_address": hex(RUNTIME_BASE + shim_offset),
            "bl": hex(bl_encoding(shim_offset)),
        },
        "uefi_fd": None if fd_data is None else {
            "bytes": len(fd_data),
            "sha256": sha256(fd_data),
            "offset": hex(fd_offset),
            "copy_to": hex(UEFI_FD_BASE),
            "copy_size_max": hex(UEFI_FD_SIZE),
        },
        "manifest": {
            "bytes": len(manifest),
            "offset": hex(manifest_offset),
            "sha256": sha256(manifest),
            "default_entry": args.default_entry,
            "timeout_ms": args.timeout_ms,
            "rtc_offset_ms": args.rtc_offset_ms,
            "clock_utc_offset_seconds": args.clock_utc_offset_seconds,
            "battery_mv_offset": args.battery_mv_offset,
            "entries": [
                {"offset": hex(e[0]), "size": hex(e[1]), "type": e[2],
                 "flags": e[3], "load_address": hex(e[4]),
                 "entry_offset": e[5], "alignment": e[7], "name": e[9]}
                for e in parsed
            ],
        },
        "fake_kernel_bytes": len(blob),
        "boot_image_bytes": boot.stat().st_size,
        "boot_image_sha256": sha256(boot.read_bytes()),
        "packed_info": info,
        "device_written": False,
        "hardware_tested": False,
        "test_method": "fastboot boot only; never flash boot_a/boot_b",
        "safety": "power-cycle returns to the unchanged normal boot chain",
    }
    (out / "manifest.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
