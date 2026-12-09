import struct
import unittest
from pathlib import Path
import gen_vectors

from protocol import (MAGIC, NO_U8, NO_U16, TYPE_HW, TYPE_SENSORS, HwStatus, Sensors, build_frame,
                      build_hw_frame, build_sensors_frame, crc16_ccitt)


class TestProtocol(unittest.TestCase):
    def test_crc_check_value(self):
        # CRC-16/CCITT-FALSE 的标准校验值
        self.assertEqual(crc16_ccitt(b"123456789"), 0x29B1)

    def test_frame_layout(self):
        f = build_frame(TYPE_HW, 0x1234, b"\x01\x02\x03")
        self.assertEqual(len(f), 10 + 3)
        self.assertEqual(f[:2], MAGIC)
        ver, typ, seq, ln = struct.unpack(">BBHH", f[2:8])
        self.assertEqual((ver, typ, seq, ln), (1, TYPE_HW, 0x1234, 3))
        self.assertEqual(struct.unpack(">H", f[-2:])[0], crc16_ccitt(f[2:-2]))

    def test_hw_frame_len(self):
        self.assertEqual(len(build_hw_frame(0, HwStatus())), 36)

    def test_seq_wraps(self):
        f = build_frame(TYPE_HW, 65536 + 5, b"")
        self.assertEqual(struct.unpack(">H", f[4:6])[0], 5)

    def test_checked_in_vectors(self):
        frames = (build_hw_frame(1, gen_vectors.VEC1) + build_hw_frame(65535, gen_vectors.VEC2)
                  + build_sensors_frame(2, gen_vectors.SENS1) + build_sensors_frame(3, gen_vectors.SENS2))
        path = Path(__file__).resolve().parents[1] / "board/tests/vectors.bin"
        self.assertEqual(frames, path.read_bytes())

    def test_nonfinite_metrics(self):
        for v in (float("nan"), float("inf"), -float("inf")):
            self.assertEqual(Sensors(v, v, v, v, v).pack(), Sensors().pack())
            self.assertEqual(HwStatus(cpu_pct_x10=v, cpu_temp_x10=v, gpu_temp_c=v).pack(),
                             HwStatus().pack())

    def test_clamp(self):
        p = HwStatus(cpu_pct_x10=5000, gpu_pct=-3).pack()
        self.assertEqual(struct.unpack(">H", p[0:2])[0], 1000)
        self.assertEqual(p[12], 0)

    def test_payload_too_long(self):
        with self.assertRaises(ValueError):
            build_frame(TYPE_HW, 0, b"\x00" * 1025)

    def test_sensors_frame(self):
        f = build_sensors_frame(7, Sensors(523, 5615, 564, 2730, 35))
        self.assertEqual(len(f), 10 + 9)
        self.assertEqual(f[3], TYPE_SENSORS)
        self.assertEqual(struct.unpack(">HHHHB", f[8:17]), (523, 5615, 564, 2730, 35))

    def test_sensors_none(self):
        self.assertEqual(struct.unpack(">HHHHB", Sensors().pack()), (NO_U16,) * 4 + (NO_U8,))

    def test_sensors_real_value_never_becomes_no_data(self):
        # 真实值太大时截到"没有数据"标记减一，不能变成"没有数据"
        p = Sensors(cpu_power_x10=999999, gpu_fan_pct=300).pack()
        self.assertEqual(struct.unpack(">H", p[0:2])[0], NO_U16 - 1)
        self.assertEqual(p[8], NO_U8 - 1)
        self.assertEqual(Sensors(cpu_clock_mhz=-5).pack()[2:4], bytes(2))

    def test_sensors_rounding(self):
        # 52.46W x10 = 524.6 -> 525
        self.assertEqual(struct.unpack(">H", Sensors(cpu_power_x10=524.6).pack()[0:2])[0], 525)


if __name__ == "__main__":
    unittest.main()
