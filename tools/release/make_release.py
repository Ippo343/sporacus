"""Makes the ready-made firmware files in dist/ and checks them (docs/releasing.md). Run it with
PlatformIO's Python; --dev allows an untagged or dirty tree and missing license files."""

import argparse
import getpass
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ENV = "esp32_s3_zero"
CHIP = "esp32s3"
TABLE = ROOT / "partitions" / "sporacus_4mb.csv"
# As PlatformIO uploads them (mode, frequency and size of the 4 MB ESP32-S3-Zero).
FLASH = ["--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "4MB"]
BOOTLOADER_OFFSET = 0x0
TABLE_OFFSET = 0x8000
TAG = re.compile(r"v\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?")
LICENSES = ("LICENSE", "THIRD-PARTY.md", "licenses")


class ReleaseError(Exception):
    pass


def partitions(csv_text):
    """{name: (offset, size)} of a partition table's CSV."""
    out = {}
    for line in csv_text.splitlines():
        fields = [field.strip() for field in line.split("#")[0].split(",")]
        if len(fields) >= 5 and fields[0]:
            out[fields[0]] = (int(fields[3], 0), int(fields[4], 0))
    return out


def table_partitions(data):
    """The same, from a built partition table."""
    out = {}
    for at in range(0, len(data) - 31, 32):
        if data[at:at + 2] != b"\xaa\x50":
            break
        offset, size = struct.unpack_from("<II", data, at + 4)
        out[data[at + 12:at + 28].rstrip(b"\0").decode("ascii")] = (offset, size)
    return out


def same_bootloader(built, merged):
    """esptool may rewrite the flash settings (bytes 2 and 3) and then the hash at the end."""
    if len(built) != len(merged):
        return False
    if built == merged:
        return True
    return built[:2] == merged[:2] and built[4:-32] == merged[4:-32]


def check_install(install, images, table):
    """`images` is [bootloader, partition table, app] as built, `table` the CSV's partitions."""
    bootloader, partition_table, app = images
    app_offset = table["app"][0]
    if table_partitions(partition_table) != table:
        raise ReleaseError("the built partition table does not match %s" % TABLE.name)
    if len(app) > table["app"][1]:
        raise ReleaseError("the app does not fit its partition")
    if len(install) != app_offset + len(app) or len(install) > table["history"][0]:
        raise ReleaseError("the install image has the wrong size or reaches into the history")
    if not same_bootloader(bootloader, install[:len(bootloader)]):
        raise ReleaseError("the bootloader in the install image differs from the built one")
    if install[TABLE_OFFSET:TABLE_OFFSET + len(partition_table)] != partition_table:
        raise ReleaseError("the partition table in the install image differs from the built one")
    if install[app_offset:] != app:
        raise ReleaseError("the app in the install image differs from the built one")
    used = bytearray(install[:app_offset])
    for offset, image in ((BOOTLOADER_OFFSET, bootloader), (TABLE_OFFSET, partition_table)):
        used[offset:offset + len(image)] = b"\xff" * len(image)
    if used.count(0xFF) != len(used):
        raise ReleaseError("the gaps in the install image are not blank")


def leaks(data, user, folders):
    """What in `data` tells of the computer it was built on."""
    needles = [b"c:/users", b"/users/", b"/home/", user.encode().lower()]
    needles += [str(folder).replace("\\", "/").encode().lower() for folder in folders]
    # Either separator, whatever the case.
    haystack = data.lower().replace(b"\\", b"/")
    return sorted({needle.decode() for needle in needles if needle and needle in haystack})


def image_valid(info):
    """From the output of esptool's image-info, which exits 0 on a bad image too."""
    return all(re.search(r"(?m)^%s: .*\(valid\)\s*$" % what, info)
               for what in ("Checksum", "Validation hash"))


def checksums(files):
    """In the format of sha256sum; `files` is {name: bytes}."""
    return "".join("%s  %s\n" % (hashlib.sha256(files[name]).hexdigest(), name)
                   for name in sorted(files))


def run(*command):
    result = subprocess.run([str(c) for c in command], cwd=ROOT, capture_output=True, text=True)
    if result.returncode != 0:
        raise ReleaseError("%s failed:\n%s%s" % (Path(str(command[0])).name, result.stdout[-3000:],
                                                  result.stderr[-3000:]))
    return result.stdout


def version(dev):
    # What build-scripts/inject_version.py builds into the app.
    described = run("git", "describe", "--tags", "--always", "--dirty").strip()
    if dev:
        return described
    if run("git", "status", "--porcelain").strip():
        raise ReleaseError("the tree is not clean")
    exact = subprocess.run(["git", "describe", "--tags", "--exact-match"], cwd=ROOT,
                           capture_output=True, text=True).stdout.strip()
    if exact != described or not TAG.fullmatch(exact):
        raise ReleaseError("HEAD needs a tag vX.Y.Z or vX.Y.Z-suffix")
    return exact


def license_files(dev):
    missing = [name for name in LICENSES if not (ROOT / name).exists()]
    if missing and not dev:
        raise ReleaseError("missing: %s" % ", ".join(missing))
    found = []
    for name in LICENSES:
        path = ROOT / name
        found += sorted(p for p in path.rglob("*") if p.is_file()) if path.is_dir() else \
            [path] if path.is_file() else []
    return found


def platformio(name):
    """An executable of PlatformIO's: pio beside this Python, or esptool among its packages."""
    exe = name + (".exe" if os.name == "nt" else "")
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR") or Path.home() / ".platformio")
    path = Path(sys.executable).parent / exe if name == "pio" else \
        core / "packages" / "tool-esptool" / exe
    found = path if path.is_file() else shutil.which(name)
    if not found:
        raise ReleaseError("no %s: run this with PlatformIO's Python" % name)
    return found


def release(dev):
    name = version(dev)
    licenses = license_files(dev)
    esptool = platformio("esptool")
    print("building " + name)
    run(platformio("pio"), "run", "-e", ENV)

    build = ROOT / ".pio" / "build" / ENV
    built = [build / part for part in ("bootloader.bin", "partitions.bin", "firmware.bin")]
    images = [path.read_bytes() for path in built]
    table = partitions(TABLE.read_text(encoding="utf-8"))

    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    for old in list(dist.glob("sporacus-*.bin")) + list(dist.glob("licenses.zip")):
        old.unlink()
    install = dist / ("sporacus-%s-install.bin" % name)
    update = dist / ("sporacus-%s-update.bin" % name)
    # For address 0. The gap up to the app is written as 0xFF, which blanks NVS: the settings,
    # WiFi, wiring and grow. The history, behind the app, is left alone.
    run(esptool, "--chip", CHIP, "merge-bin", "-o", install, *FLASH,
        hex(BOOTLOADER_OFFSET), built[0], hex(TABLE_OFFSET), built[1], hex(table["app"][0]),
        built[2])
    shutil.copyfile(built[2], update)  # for the app's offset, keeps everything saved

    check_install(install.read_bytes(), images, table)
    print("offsets and contents match: bootloader 0x0, partition table 0x%x, app 0x%x, end 0x%x"
          % (TABLE_OFFSET, table["app"][0], install.stat().st_size))
    for path in (built[0], update):
        if not image_valid(run(esptool, "image-info", path)):
            raise ReleaseError("esptool rejects " + path.name)
        print("esptool image check passed: " + path.name)
    if name.encode() + b"\0" not in images[2]:
        raise ReleaseError("the app does not carry the version " + name)
    print("the app's version string is " + name)
    for path in (install, update):
        found = leaks(path.read_bytes(), getpass.getuser(), [Path.home(), ROOT])
        if found:
            raise ReleaseError("%s tells of this computer: %s" % (path.name, ", ".join(found)))
    print("no local paths or user name in the images")

    outputs = [install, update]
    if licenses:
        outputs.append(dist / "licenses.zip")
        with zipfile.ZipFile(outputs[-1], "w", zipfile.ZIP_DEFLATED) as archive:
            for path in licenses:
                archive.write(path, path.relative_to(ROOT).as_posix())
    sums = dist / "SHA256SUMS.txt"
    sums.write_text(checksums({p.name: p.read_bytes() for p in outputs}), encoding="ascii",
                    newline="\n")
    for path in outputs + [sums]:
        print("  dist/%s  %d bytes" % (path.name, path.stat().st_size))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dev", action="store_true",
                        help="allow a dirty or untagged tree and missing licenses, for tests")
    try:
        release(parser.parse_args().dev)
    except ReleaseError as error:
        sys.exit("make_release: %s" % error)


if __name__ == "__main__":
    main()
