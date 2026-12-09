"""afterburner.parse 的单元测试：构造假的共享内存内容，不需要真的运行 Afterburner"""
import mmap
import sys
import uuid
from unittest.mock import patch
import afterburner
import struct
import unittest

from afterburner import DATA_OFFSET, NAME_LEN, SIGNATURE, SIGNATURE_DEAD, parse

ENTRY_SIZE = 1324
HDR_SIZE = 32
FLT_MAX = 3.4028234663852886e38


def make_shm(entries, t=1000, sig=SIGNATURE, entry_size=ENTRY_SIZE):
    hdr = struct.pack("<IIIIII", sig, 0x20000, HDR_SIZE, len(entries), entry_size, t)
    hdr += b"\0" * (HDR_SIZE - len(hdr))
    body = b""
    for name, value in entries:
        e = bytearray(entry_size)
        e[:len(name)] = name.encode()
        struct.pack_into("<f", e, DATA_OFFSET, value)
        body += bytes(e)
    return hdr + body


SAMPLE = [("GPU1 temperature", 46.0), ("CPU temperature", 55.25), ("CPU power", 52.5),
          ("CPU clock", 5615.0), ("Framerate", FLT_MAX)]


class TestParse(unittest.TestCase):
    def test_invalid_layouts(self):
        for index, value in [(1, 0x30000), (2, 12), (2, 0xffffffff), (3, 4097), (4, 65537)]:
            buf = bytearray(make_shm(SAMPLE))
            struct.pack_into("<I", buf, index * 4, value)
            self.assertEqual(parse(buf, now=1000), {})

    def test_bad_name_and_infinities_preserve_other_metrics(self):
        buf = bytearray(make_shm([("X", 1), ("CPU clock", float("inf")),
                                  ("CPU power", float("-inf")), ("CPU temperature", 55)]))
        buf[HDR_SIZE] = 255
        self.assertEqual(parse(buf, now=1000), {"cpu_temp": 55})

    @unittest.skipUnless(sys.platform == "win32", "Windows named mapping")
    def test_private_mapping_size_checked_by_windows(self):
        name = "pcmon-test-" + uuid.uuid4().hex
        buf = make_shm(SAMPLE)
        with mmap.mmap(-1, len(buf), tagname=name) as view, patch.object(afterburner, "SHM_NAME", name):
            view[:] = buf
            self.assertEqual(afterburner._read_shm(), buf)
            struct.pack_into("<I", view, 12, 128)
            self.assertEqual(afterburner._read_shm(), b"")

    def test_normal(self):
        self.assertEqual(parse(make_shm(SAMPLE), now=1001),
                         {"cpu_temp": 55.25, "cpu_power": 52.5, "cpu_clock": 5615.0})

    def test_flt_max_means_no_data(self):
        r = parse(make_shm([("CPU temperature", FLT_MAX), ("CPU power", 10.0)]), now=1000)
        self.assertEqual(r, {"cpu_power": 10.0})

    def test_nan_ignored(self):
        self.assertEqual(parse(make_shm([("CPU temperature", float("nan"))]), now=1000), {})

    def test_dead_signature(self):
        # Afterburner 退出时把 signature 改成 0xDEAD
        self.assertEqual(parse(make_shm(SAMPLE, sig=SIGNATURE_DEAD), now=1000), {})

    def test_stale_time(self):
        # 超过 5 秒没刷新（Afterburner 卡住），不能用旧数据
        self.assertEqual(parse(make_shm(SAMPLE, t=1000), now=1006), {})
        self.assertNotEqual(parse(make_shm(SAMPLE, t=1000), now=1005), {})

    def test_truncated(self):
        buf = make_shm(SAMPLE)
        self.assertEqual(parse(buf[:-1], now=1000), {})
        self.assertEqual(parse(b"", now=1000), {})
        self.assertEqual(parse(buf[:10], now=1000), {})

    def test_entry_too_small(self):
        # entry_size 比 data 字段的位置还小，说明格式不认识
        self.assertEqual(parse(make_shm([], entry_size=100), now=1000), {})

    def test_name_full_length_without_nul(self):
        long_name = "X" * NAME_LEN
        self.assertEqual(parse(make_shm([(long_name, 1.0)] + SAMPLE[1:2]), now=1000), {"cpu_temp": 55.25})


if __name__ == "__main__":
    unittest.main()
