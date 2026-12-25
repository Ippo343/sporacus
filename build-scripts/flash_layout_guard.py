"""Keeps a USB flash out of the NVS and history partitions.

The Arduino builder also flashes boot_app0.bin (a blank otadata image) at 0xE000. Our table has no
otadata, and 0xE000 is inside NVS, so the upload would corrupt the saved settings every time. The
image is removed from the upload, and then every image that is left is checked against the data
partitions, after each firmware build and again before an upload.
"""

import os
import re
import sys

Import("env")  # noqa: F821  (injected by PlatformIO/SCons)

PROTECTED = ("nvs", "history")


def is_boot_app0(path):
    return os.path.basename(env.subst(str(path))).lower() == "boot_app0.bin"  # noqa: F821


def remove_boot_app0():
    images = env.get("FLASH_EXTRA_IMAGES", [])  # noqa: F821
    env.Replace(FLASH_EXTRA_IMAGES=[i for i in images if not is_boot_app0(i[1])])  # noqa: F821

    flags = []
    for flag in env.get("UPLOADERFLAGS", []):  # noqa: F821
        if is_boot_app0(flag):
            flags.pop()  # its offset
        else:
            flags.append(flag)
    env.Replace(UPLOADERFLAGS=flags)  # noqa: F821


def protected_ranges():
    ranges = {}
    with open(env.subst("$PARTITIONS_TABLE_CSV"), "r", encoding="utf-8") as f:  # noqa: F821
        for line in f:
            fields = [field.strip() for field in line.split(",")]
            if fields[0] in PROTECTED:
                ranges[fields[0]] = (int(fields[3], 0), int(fields[3], 0) + int(fields[4], 0))
    if sorted(ranges) != sorted(PROTECTED):
        sys.exit("flash_layout_guard: the partition table must have %s" % ", ".join(PROTECTED))
    return ranges


def upload_images():
    """(offset, path) for everything the upload command writes."""
    flags = [env.subst(str(f)) for f in env.get("UPLOADERFLAGS", [])]  # noqa: F821
    images = [(int(flags[i], 16), flags[i + 1]) for i in range(len(flags) - 1)
              if re.fullmatch(r"0x[0-9a-fA-F]+", flags[i])]
    app = os.path.join("$BUILD_DIR", "${PROGNAME}.bin")
    images.append((int(env.subst("$ESP32_APP_OFFSET"), 0), env.subst(app)))  # noqa: F821
    return sorted(images)


def check(*_args, **_kwargs):
    ranges = protected_ranges()
    images = upload_images()
    if len(images) < 3:  # bootloader, partition table, app
        sys.exit("flash_layout_guard: cannot read the upload command; update this script")
    print("flash_layout_guard: upload writes")
    for offset, path in images:
        if not os.path.isfile(path):
            sys.exit("flash_layout_guard: missing image %s" % path)
        end = offset + os.path.getsize(path)
        print("  0x%06x-0x%06x %s" % (offset, end, os.path.basename(path)))
        for name, (start, stop) in ranges.items():
            if offset < stop and start < end:
                sys.exit("flash_layout_guard: %s would overwrite the %s partition" % (path, name))


remove_boot_app0()
env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", check)  # noqa: F821
env.AddPreAction("upload", check)  # noqa: F821
