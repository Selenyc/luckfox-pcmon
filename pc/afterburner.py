"""从 MSI Afterburner 的共享内存读 CPU 温度、功耗、频率。

为什么用它：Windows 下读 CPU 温度要内核驱动（LibreHardwareMonitor 需要管理员权限运行）。
Afterburner 本来就在后台运行，它把监控数据放在一块名为 "MAHMSharedMemory" 的共享内存里，
普通权限就能读。

共享内存格式（小端，来自 Afterburner 自带 SDK 的 MAHMSharedMemory.h，v2.0）：
  头部：signature(4)='MAHM'  version(4)  header_size(4)  num_entries(4)  entry_size(4)
        time(4，上次刷新的 Unix 时间)  ...（共 header_size 字节）
  之后 num_entries 个条目，每个 entry_size 字节：
        src_name[260]  src_units[260]  localized_name[260]  localized_units[260]
        format[260]  data(float，偏移 1300)  min(float)  max(float)  flags ...
  没有数据的条目 data = FLT_MAX（约 3.4e38），比如没开游戏时的帧率。

注意：
- Afterburner 退出时会把 signature 改成 0xDEAD；还有可能卡住不刷新。所以每次都检查
  signature 和 time，太旧就当作没有数据，不能把几分钟前的温度当成现在的。
- 每次读都重新打开、读完就关。如果一直开着，Afterburner 退出后这块内存会因为我们
  还引用着而留下来，里面是退出前的旧数据。
"""
import struct
import sys
import time

SHM_NAME = "MAHMSharedMemory"
SIGNATURE = 0x4D41484D  # 'MAHM'
SIGNATURE_DEAD = 0xDEAD
HEADER_FMT = "<IIIIII"  # signature, version, header_size, num_entries, entry_size, time
NAME_LEN = 260
DATA_OFFSET = 1300
MAX_AGE_S = 5  # Afterburner 默认 1 秒刷新一次，超过 5 秒没刷新就不信它
NO_DATA = 1e30  # 比这个大就是 FLT_MAX，表示没有数据

# 我们要的条目（src_name 是英文原名，不随界面语言变化）
WANTED = {"CPU temperature": "cpu_temp", "CPU power": "cpu_power", "CPU clock": "cpu_clock"}


HEADER_SIZE = struct.calcsize(HEADER_FMT)
MAX_SNAPSHOT = 16 * 1024 * 1024


def _snapshot_size(header):
    sig, ver, hdr_size, count, stride, _ = header
    if (sig != SIGNATURE or ver >> 16 != 2 or hdr_size < HEADER_SIZE
            or count > 4096 or not DATA_OFFSET + 4 <= stride <= 65536):
        return 0
    size = hdr_size + count * stride
    return size if size <= MAX_SNAPSHOT else 0


def parse(buf: bytes, now: float) -> dict:
    """解析共享内存内容，返回 {"cpu_temp": 55.2, ...}；没有的项不在字典里。

    和操作系统无关，单元测试直接喂构造好的 bytes。
    """
    if len(buf) < struct.calcsize(HEADER_FMT):
        return {}
    header = struct.unpack_from(HEADER_FMT, buf)
    _, _, hdr_size, n, esz, t = header
    size = _snapshot_size(header)
    if not size or size > len(buf):  # 包括 0xDEAD（正在退出）
        return {}
    if abs(now - t) > MAX_AGE_S:
        return {}
    out = {}
    for i in range(n):
        off = hdr_size + i * esz
        name = buf[off:off + NAME_LEN].split(b"\0", 1)[0].decode("ascii", "replace")
        key = WANTED.get(name)
        if key is None:
            continue
        (v,) = struct.unpack_from("<f", buf, off + DATA_OFFSET)
        if v == v and abs(v) < NO_DATA:  # v == v 排除 NaN
            out[key] = v
    return out


def _read_shm() -> bytes:
    """打开共享内存，复制出全部内容后马上关闭；Afterburner 没运行时返回 b""。"""
    import ctypes
    from ctypes import wintypes as w

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.OpenFileMappingW.restype = w.HANDLE
    k32.OpenFileMappingW.argtypes = [w.DWORD, w.BOOL, w.LPCWSTR]
    k32.MapViewOfFile.restype = ctypes.c_void_p
    k32.MapViewOfFile.argtypes = [w.HANDLE, w.DWORD, w.DWORD, w.DWORD, ctypes.c_size_t]
    k32.UnmapViewOfFile.argtypes = [ctypes.c_void_p]
    k32.CloseHandle.argtypes = [w.HANDLE]
    FILE_MAP_READ = 4

    h = k32.OpenFileMappingW(FILE_MAP_READ, False, SHM_NAME)
    if not h:
        return b""
    try:
        def copy_view(size):
            p = k32.MapViewOfFile(h, FILE_MAP_READ, 0, 0, size)
            if not p:
                return b""
            try:
                return ctypes.string_at(p, size)
            finally:
                k32.UnmapViewOfFile(p)

        header = copy_view(HEADER_SIZE)
        size = _snapshot_size(struct.unpack(HEADER_FMT, header)) if header else 0
        return copy_view(size) if size else b""
    finally:
        k32.CloseHandle(h)


def read() -> dict:
    if sys.platform != "win32":
        return {}
    try:
        return parse(_read_shm(), time.time())
    except OSError:
        return {}


if __name__ == "__main__":
    print(read())
