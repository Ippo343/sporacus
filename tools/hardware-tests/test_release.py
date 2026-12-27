"""The pure parts of tools/release/make_release.py."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "release"))
import make_release as release  # noqa: E402

CSV = """# Name, Type, SubType, Offset, Size, Flags
nvs,     data, nvs,     0x9000,   0x27000,
app,     app,  factory, 0x30000,  0x1F0000,
history, data, 0x40,    0x220000, 0x1E0000,
"""


def built_table(table):
    return b"".join(struct.pack("<HBBII16sI", 0x50AA, 0, 0, offset, size, name.encode(), 0)
                    for name, (offset, size) in table.items()) + b"\xff" * 32


class MakeReleaseTest(unittest.TestCase):
    def setUp(self):
        self.table = release.partitions(CSV)
        bootloader = b"\xe9\x03\x02\x2f" + b"b" * 100
        self.images = [bootloader, built_table(self.table), b"app" * 100]

    def install(self):
        data = bytearray(b"\xff" * 0x30000) + self.images[2]
        data[:len(self.images[0])] = self.images[0]
        data[0x8000:0x8000 + len(self.images[1])] = self.images[1]
        return data

    def test_tables(self):
        self.assertEqual(self.table["app"], (0x30000, 0x1F0000))
        self.assertEqual(release.table_partitions(self.images[1]), self.table)

    def test_the_real_table_has_what_is_checked(self):
        table = release.partitions(release.TABLE.read_text(encoding="utf-8"))
        self.assertEqual(table["app"][0] + table["app"][1], table["history"][0])

    def test_tags(self):
        for tag in ("v0.1.0", "v10.2.3-rc.1"):
            self.assertTrue(release.TAG.fullmatch(tag), tag)
        for tag in ("0.1.0", "v0.1", "v0.1.0 ", "v0.1.0-", "v0.1.0-a/b"):
            self.assertFalse(release.TAG.fullmatch(tag), tag)

    def test_a_good_install_image_passes(self):
        release.check_install(bytes(self.install()), self.images, self.table)

    def test_a_patched_bootloader_header_passes(self):
        data = self.install()
        data[2] = 0
        release.check_install(bytes(data), self.images, self.table)

    def test_any_other_difference_fails(self):
        for at in (10, 0x8000, 0x9000, 0x2FFFF, 0x30001):
            data = self.install()
            data[at] ^= 1
            with self.assertRaises(release.ReleaseError, msg=hex(at)):
                release.check_install(bytes(data), self.images, self.table)

    def test_reaching_into_the_history_fails(self):
        self.table["history"] = (0x30010, 0x1000)
        self.images[1] = built_table(self.table)
        with self.assertRaises(release.ReleaseError):
            release.check_install(bytes(self.install()), self.images, self.table)

    def test_leaks(self):
        folders = [r"D:\work\box"]
        for data in (rb"C:\Users\x", b"c:/users/x", b"/home/x", b"by Somebody", rb"d:\Work\box\a.c"):
            self.assertTrue(release.leaks(data, "somebody", folders), data)
        self.assertEqual(release.leaks(b"platformio/cores/esp32/a.c", "somebody", folders), [])

    def test_image_check(self):
        good = "Checksum: 0x48 (valid)\nValidation hash: ab12 (valid)\n"
        self.assertTrue(release.image_valid(good))
        self.assertFalse(release.image_valid(good.replace("ab12 (valid)", "ab12 (invalid)")))
        self.assertFalse(release.image_valid(""))

    def test_checksums(self):
        self.assertEqual(
            release.checksums({"b": b"", "a": b""}).splitlines()[0],
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  a")


if __name__ == "__main__":
    unittest.main()
