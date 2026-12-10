"""采集电脑硬件状态，每秒通过 TCP 发一帧给板子上的 pcmon。

用法：python sender.py [--host 172.32.0.93] [--port 9000] [--interval 1.0] [--log 文件]

- 连不上或断开时自动重连，等待时间 5、10、20、40 秒递增，最多 60 秒，连上后复位
- 同一种连接错误只在第一次记完整日志，之后每 10 分钟汇总一条（错误类型变了立即记），
  避免长时间断线把轮转日志冲掉、丢失断线起点
- GPU 数据来自 NVML（nvidia-ml-py）。开机自启时显卡驱动可能还没准备好，
  读不到就每 30 秒重试一次初始化
- CPU 温度、功耗、频率从 MSI Afterburner 的共享内存读（见 afterburner.py），
  Afterburner 没运行时这几项发"没有数据"，板子显示 --
- 每次发两帧：type 1 硬件状态 + type 2 功耗/频率/风扇，seq 共用一个计数
- 同一时间只允许运行一个：板子收到新连接会顶掉旧连接，两个 sender 会互相踢
- 本机推图 HTTP 接口默认关闭，要用 --enable-http（或 PCMON_ENABLE_HTTP=1）才开；
  开了之后请求体最大 2 MB、每个连接 5 秒读写超时
- --host / --bind / --api-token 都可以用环境变量 PCMON_HOST / PCMON_BIND /
  PCMON_API_TOKEN 覆盖，方便计划任务和不同机器共用一套启动参数
"""
import argparse
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import logging
import logging.handlers
import math
import os
import queue
import socket
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit

import psutil

import afterburner
from protocol import (
    IMG_FRAME_BYTES,
    NO_CPU_TEMP,
    NO_GPU_TEMP,
    HwStatus,
    Sensors,
    build_hw_frame,
    build_image_frames,
    build_mode_frame,
    build_sensors_frame,
)

try:
    import pynvml
except ImportError:  # 没装 nvidia-ml-py 也能跑，只是没有 GPU 数据
    pynvml = None

log = logging.getLogger("sender")

SINGLE_INSTANCE_PORT = 47913  # 只在本机 127.0.0.1 上占用，用来防止重复运行
DEFAULT_API_PORT = 9001       # 本机推图/切屏 HTTP 接口（仅监听 127.0.0.1），默认不启动
GPU_RETRY_S = 30
MAX_BODY_BYTES = 2 * 1024 * 1024  # 请求体上限：再大的 Content-Length 直接拒收，不读进内存
HTTP_TIMEOUT_S = 5                 # 每个连接的读写超时：对方开了连接不出数据，线程不会一直挂着


def _env_flag(name: str) -> bool:
    """环境变量当开关用：1 / true / yes / on 算开，其余都算关"""
    return os.environ.get(name, "").strip().lower() in ("1", "true", "yes", "on")


class _PushHTTPServer(ThreadingHTTPServer):
    daemon_threads = True  # 请求线程不挡进程退出，stop() 不会卡在某个慢连接上


class LocalPushServer:
    """本机 127.0.0.1 HTTP 接收口，供本机其他程序毫秒级推图或切屏。

    默认不启动（enabled=False）：只有显式 --enable-http / PCMON_ENABLE_HTTP 才监听。
    只监听 127.0.0.1，局域网里别的机器连不上。给了 token 之后，每个请求都要带
    X-API-Token 或 Authorization: Bearer <token>，不带就回 401。
    请求体超过 MAX_BODY_BYTES 直接 413 并断开，连接读写超时 HTTP_TIMEOUT_S 秒。
    """

    def __init__(self, port: int, token: str = "", enabled: bool = False):
        self.port = port
        self.token = token or ""
        self.enabled = bool(enabled)
        self.queue: queue.Queue = queue.Queue(maxsize=4)
        self.wake = threading.Event()
        self.connected = False
        self.latest_metrics = None
        self._httpd = None
        self._thread = None

    def enqueue(self, item):
        # 队列满时丢掉旧的待发项，永远保留最新画面
        while True:
            try:
                self.queue.put_nowait(item)
                break
            except queue.Full:
                try:
                    self.queue.get_nowait()
                except queue.Empty:
                    break
        self.wake.set()

    def start(self):
        if not self.enabled or self.port <= 0:
            log.info("本机推图接口未开启（需要 --enable-http 或 PCMON_ENABLE_HTTP=1）")
            return
        parent = self

        class Handler(BaseHTTPRequestHandler):
            # StreamRequestHandler.setup() 会拿它给连接设 socket 超时
            timeout = HTTP_TIMEOUT_S

            def log_message(self, fmt, *args):
                pass

            def _reply(self, code: int, obj: dict):
                body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def _reply_and_close(self, code: int, obj: dict):
                """请求体没读完就回绝：直接断开，免得对方还在发的时候我们卡住"""
                self.close_connection = True
                try:
                    self._reply(code, obj)
                except (socket.timeout, OSError):
                    pass

            def _read_body(self, length: int):
                """按 Content-Length 读请求体；超时或连接断了就回 408 并断开，返回 None"""
                try:
                    return self.rfile.read(length)
                except (socket.timeout, OSError):
                    self._reply_and_close(408, {"ok": False, "error": "request timeout"})
                    return None

            def _authorized(self) -> bool:
                """没设 token 就放行；设了就要求 X-API-Token 或 Authorization: Bearer"""
                if not parent.token:
                    return True
                given = self.headers.get("X-API-Token") or ""
                auth = self.headers.get("Authorization") or ""
                if auth[:7].lower() == "bearer ":
                    given = auth[7:].strip()
                # 用 compare_digest 比，避免靠比较耗时猜 token
                return hmac.compare_digest(given, parent.token)

            def _int_arg(self, values, default: int, name: str):
                """查询参数里的整数；不是整数就回 400，返回 None"""
                try:
                    return int(values[0] if values else default)
                except ValueError:
                    self._reply(400, {"ok": False, "error": f"{name} must be an integer"})
                    return None

            def do_GET(self):
                if not self._authorized():
                    self._reply(401, {"ok": False, "error": "unauthorized"})
                    return
                path = urlsplit(self.path).path
                if path == "/health":
                    self._reply(200, {"ok": True, "connected": parent.connected})
                elif path == "/metrics":
                    self._reply(200, {
                        "ok": True,
                        "connected": parent.connected,
                        "metrics": parent.latest_metrics,
                    })
                else:
                    self._reply(404, {"ok": False, "error": "not found"})

            def do_POST(self):
                if not self._authorized():
                    # 请求体没读，直接关连接，免得对方还在发的时候我们卡住
                    self._reply_and_close(401, {"ok": False, "error": "unauthorized"})
                    return
                u = urlsplit(self.path)
                qs = parse_qs(u.query)
                try:
                    length = int(self.headers.get("Content-Length") or "0")
                except ValueError:
                    self._reply_and_close(400, {"ok": False, "error": "invalid Content-Length"})
                    return
                if length < 0:
                    self._reply_and_close(400, {"ok": False, "error": "invalid Content-Length"})
                    return
                # 不管哪个路径，先卡请求体大小：Content-Length 再大也不读进内存
                if length > MAX_BODY_BYTES:
                    self._reply_and_close(413, {
                        "ok": False,
                        "error": f"body too large (max {MAX_BODY_BYTES} bytes)",
                    })
                    return
                if u.path == "/image":
                    if length != IMG_FRAME_BYTES:
                        self._reply_and_close(400, {"ok": False, "error": f"expected {IMG_FRAME_BYTES} bytes, got {length}"})
                        return
                    data = self._read_body(length)
                    if data is None:
                        return
                    if len(data) != IMG_FRAME_BYTES:
                        self._reply(400, {"ok": False, "error": "incomplete body"})
                        return
                    # 请求体已经读完，这里再校验 hold，回 400 时不会把连接打断
                    hold = self._int_arg(qs.get("hold"), 15, "hold")
                    if hold is None:
                        return
                    parent.enqueue(("image", data, max(0, min(hold, 65535))))
                    self._reply(200, {"ok": True, "connected": parent.connected, "hold": hold})
                elif u.path == "/mode":
                    if length > 0:
                        if self._read_body(length) is None:
                            return
                    mode = self._int_arg(qs.get("mode"), 0, "mode")
                    if mode is None:
                        return
                    parent.enqueue(("mode", 1 if mode else 0))
                    self._reply(200, {"ok": True, "connected": parent.connected, "mode": 1 if mode else 0})
                else:
                    self._reply(404, {"ok": False, "error": "not found"})

        try:
            self._httpd = _PushHTTPServer(("127.0.0.1", self.port), Handler)
            self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True, name="local-push-api")
            self._thread.start()
            log.info("本地推图接口已监听 http://127.0.0.1:%d（%s；请求体上限 %d 字节，超时 %d 秒）",
                     self.port, "需要令牌" if self.token else "未设令牌，本机任意程序可访问",
                     MAX_BODY_BYTES, HTTP_TIMEOUT_S)
        except OSError as e:
            log.warning("本地推图接口启动失败（127.0.0.1:%d，%s），仅保留硬件监控", self.port, e)
            self._httpd = None

    def stop(self):
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
            self._httpd = None


class GpuReader:
    def __init__(self):
        self.handle = None
        self.next_try = 0.0
        self._try_init()

    def _try_init(self):
        if pynvml is None:
            return
        self.next_try = time.monotonic() + GPU_RETRY_S
        try:
            pynvml.nvmlInit()
            try:
                self.handle = pynvml.nvmlDeviceGetHandleByIndex(0)
            except pynvml.NVMLError:
                pynvml.nvmlShutdown()
                raise
        except pynvml.NVMLError as e:
            log.warning("GPU 暂不可用（%s），%d 秒后重试", e, GPU_RETRY_S)

    def close(self):
        if self.handle is not None:
            self.handle = None
            try:
                pynvml.nvmlShutdown()
            except pynvml.NVMLError:
                pass

    def read(self):
        """返回 ((占用%, 温度℃, 已用显存MB, 总显存MB), (功耗W, 频率MHz, 风扇%))

        第二组里读不到的项是 None。
        """
        none = ((0, NO_GPU_TEMP, 0, 0), (None, None, None))
        if self.handle is None:
            if pynvml is not None and time.monotonic() >= self.next_try:
                self._try_init()
            if self.handle is None:
                return none
        try:
            util = pynvml.nvmlDeviceGetUtilizationRates(self.handle).gpu
            temp = pynvml.nvmlDeviceGetTemperature(self.handle, pynvml.NVML_TEMPERATURE_GPU)
            mem = pynvml.nvmlDeviceGetMemoryInfo(self.handle)
            try:
                power = pynvml.nvmlDeviceGetPowerUsage(self.handle) / 1000
            except pynvml.NVMLError_NotSupported:
                power = None
            try:
                clock = pynvml.nvmlDeviceGetClockInfo(self.handle, pynvml.NVML_CLOCK_GRAPHICS)
            except pynvml.NVMLError_NotSupported:
                clock = None
        except pynvml.NVMLError as e:
            # 驱动更新、显卡重置后句柄会失效，丢掉重新初始化
            log.warning("读取 GPU 失败（%s），稍后重新初始化", e)
            self.close()
            self.next_try = time.monotonic() + GPU_RETRY_S
            return none
        try:
            fan = pynvml.nvmlDeviceGetFanSpeed(self.handle)
        except pynvml.NVMLError:  # 有的卡（比如笔记本）没有风扇读数，不影响其他数据
            fan = None
        return (util, temp, mem.used >> 20, mem.total >> 20), (power, clock, fan)


class Collector:
    def __init__(self):
        self.gpu = GpuReader()
        try:
            psutil.cpu_percent(interval=None)  # 建立基准
        except (psutil.Error, OSError):
            pass
        self.last_net = None
        self.last_t = time.monotonic()

    def sample(self):
        """返回 (HwStatus, Sensors)"""
        now = time.monotonic()
        dt = max(now - self.last_t, 1e-3)
        net = psutil.net_io_counters()
        rx = tx = 0
        if net is not None and self.last_net is not None:
            rx = (net.bytes_recv - self.last_net.bytes_recv) / dt / 1024
            tx = (net.bytes_sent - self.last_net.bytes_sent) / dt / 1024
        self.last_net, self.last_t = net, now

        vm = psutil.virtual_memory()
        (gpu_pct, gpu_temp, vram_used, vram_total), (gpu_w, gpu_mhz, gpu_fan) = self.gpu.read()
        ab = afterburner.read()
        cpu_temp = ab.get("cpu_temp")
        cpu_w = ab.get("cpu_power")
        cpu_mhz = ab.get("cpu_clock")
        hw = HwStatus(
            cpu_pct_x10=round(psutil.cpu_percent(interval=None) * 10),
            cpu_temp_x10=NO_CPU_TEMP if cpu_temp is None else round(cpu_temp * 10),
            mem_used_mb=(vm.total - vm.available) >> 20,
            mem_total_mb=vm.total >> 20,
            gpu_pct=gpu_pct,
            gpu_temp_c=gpu_temp,
            vram_used_mb=vram_used,
            vram_total_mb=vram_total,
            net_rx_kbs=max(0, round(rx)),  # 网卡计数器重置时差值可能为负
            net_tx_kbs=max(0, round(tx)),
        )
        sens = Sensors(
            cpu_power_x10=None if cpu_w is None else cpu_w * 10,
            cpu_clock_mhz=cpu_mhz,
            gpu_power_x10=None if gpu_w is None else gpu_w * 10,
            gpu_clock_mhz=gpu_mhz,
            gpu_fan_pct=gpu_fan,
        )
        return hw, sens


BACKOFF_START_S = 5
BACKOFF_MAX_S = 60
LOG_SUMMARY_S = 600  # 同一错误持续时，每隔这么久汇总记一条


def _error_key(e: BaseException):
    """区分"同一种错误"：异常类型 + 错误码（Windows 优先 winerror）"""
    code = getattr(e, "winerror", None) or getattr(e, "errno", None)
    return type(e).__name__, code


class ReconnectPolicy:
    """重连退避 + 失败日志节流。不碰 socket，时钟可注入，便于离线测试。"""

    def __init__(self, logger=None, clock=time.monotonic,
                 start=BACKOFF_START_S, cap=BACKOFF_MAX_S, summary_every=LOG_SUMMARY_S):
        self.log = logger or log
        self.clock = clock
        self.start, self.cap, self.summary_every = start, cap, summary_every
        self.reset()

    def reset(self):
        self.delay = self.start
        self.fail_count = 0          # 本次断线累计失败次数
        self.first_fail_t = None     # 本次断线第一次失败的时刻
        self.last_key = None
        self.last_log_t = None
        self.suppressed = 0          # 上次记日志以来被省略的失败次数

    def on_failure(self, e: BaseException) -> float:
        """记一次失败，按需写日志，返回这次应等待的秒数"""
        now = self.clock()
        wait = self.delay
        key = _error_key(e)
        self.fail_count += 1
        if self.first_fail_t is None:
            self.first_fail_t = now
        if key != self.last_key:
            if self.last_key is None:
                self.log.info("连接失败（%s），%d 秒后重试；同类错误后续每 %d 分钟汇总一次",
                              e, wait, self.summary_every // 60)
            else:
                self.log.info("连接错误变化：%s（此前同类错误又省略 %d 次），%d 秒后重试",
                              e, self.suppressed, wait)
            self.last_key, self.last_log_t, self.suppressed = key, now, 0
        elif now - self.last_log_t >= self.summary_every:
            self.log.info("仍连接失败（%s）：本次断线已 %d 分钟、共失败 %d 次，近 %d 分钟省略 %d 条，当前间隔 %d 秒",
                          e, (now - self.first_fail_t) // 60, self.fail_count,
                          (now - self.last_log_t) // 60, self.suppressed + 1, wait)
            self.last_log_t, self.suppressed = now, 0
        else:
            self.suppressed += 1
        self.delay = min(self.delay * 2, self.cap)
        return wait

    def on_success(self, host, port):
        if self.fail_count:
            self.log.info("已连接 %s:%d（断线期间失败 %d 次，历时 %d 秒）",
                          host, port, self.fail_count, self.clock() - self.first_fail_t)
        else:
            self.log.info("已连接 %s:%d", host, port)
        self.reset()


def connect(host: str, port: int, bind: str, policy: ReconnectPolicy = None,
            sleep=time.sleep, create=socket.create_connection, defer_success=False) -> socket.socket:
    """一直重试到连上为止。

    bind 是电脑在 USB 网卡上的地址，留空表示不绑定。不绑定时要注意：172.32.x.x
    不属于私有网段，USB 网卡断开后系统会把连接从默认网关发出去，被局域网里的透明代理
    "假装"接受，程序会以为连上了板子，数据实际全部丢掉。绑定了网卡地址，网卡不在时
    连接会直接失败，但地址写错（别的机器没这块网卡）会直接报 WinError 10049。
    所以默认不绑定，机器上有透明代理时再用 --bind / PCMON_BIND 指定。
    """
    policy = policy or ReconnectPolicy()
    while True:
        s = None
        try:
            s = create((host, port), timeout=3, source_address=(bind, 0) if bind else None)
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)  # 小包立即发，不等合并
            s.settimeout(3)
            if not defer_success:
                policy.on_success(host, port)
            return s
        except OSError as e:
            if s is not None:
                s.close()
            sleep(policy.on_failure(e))


def single_instance_lock():
    """占用本机一个端口当锁；已经有一个 sender 在跑时返回 None"""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):  # Windows：禁止别人复用这个端口
        s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    try:
        s.bind(("127.0.0.1", SINGLE_INSTANCE_PORT))
    except OSError:
        s.close()
        return None
    return s


def setup_logging(path):
    if path:
        # 用 pythonw 无窗口运行时没有控制台，只写文件；最多 1MB x 3 份
        h = logging.handlers.RotatingFileHandler(path, maxBytes=1 << 20, backupCount=2, encoding="utf-8")
    else:
        h = logging.StreamHandler(sys.stdout)
    h.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(message)s", "%Y-%m-%d %H:%M:%S"))
    logging.basicConfig(level=logging.INFO, handlers=[h])


def main():
    ap = argparse.ArgumentParser()
    # 172.32.0.93 是 Luckfox Pico 官方固件里 USB RNDIS 网卡的默认地址
    ap.add_argument("--host", default=os.environ.get("PCMON_HOST") or "172.32.0.93",
                    help="板子地址（环境变量 PCMON_HOST），默认 172.32.0.93，"
                         "即 Luckfox Pico 官方固件 USB RNDIS 网卡的默认地址")
    ap.add_argument("--port", type=int, default=9000)
    ap.add_argument("--bind", default=os.environ.get("PCMON_BIND", ""),
                    help="本机源地址（环境变量 PCMON_BIND），默认不绑定。"
                         "局域网里有透明代理会假装接受 172.32.x.x 的连接，"
                         "这时指定本机 USB 网卡地址，网卡不在时连接直接失败")
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--enable-http", action="store_true", default=_env_flag("PCMON_ENABLE_HTTP"),
                    help="开启本机推图 HTTP 接口（环境变量 PCMON_ENABLE_HTTP=1 也行）。"
                         "默认关闭：只跑硬件监控，不监听任何本机端口")
    ap.add_argument("--api-port", type=int, default=DEFAULT_API_PORT,
                    help="本机推图 HTTP 端口（仅在 --enable-http 时生效），0 表示不开")
    ap.add_argument("--api-token", default=os.environ.get("PCMON_API_TOKEN", ""),
                    help="本机推图接口的访问令牌（环境变量 PCMON_API_TOKEN）。"
                         "设置后每个请求都要带 X-API-Token 或 Authorization: Bearer <token>")
    ap.add_argument("--log", help="日志文件路径，不给就打印到控制台")
    ap.add_argument("-v", "--verbose", action="store_true", help="每帧打印一次数据")
    args = ap.parse_args()
    if not 1 <= args.port <= 65535 or not math.isfinite(args.interval) or args.interval <= 0:
        ap.error("端口应为 1–65535，采样间隔必须是正的有限数值")
    setup_logging(args.log)

    lock = single_instance_lock()
    if lock is None:
        log.error("已经有一个 sender 在运行，退出")
        sys.exit(1)

    log.info("sender 启动，目标 %s:%d，源地址 %s", args.host, args.port, args.bind or "不绑定")
    push_srv = LocalPushServer(args.api_port, args.api_token, enabled=args.enable_http)
    push_srv.start()
    collector = None
    seq = 0
    policy = ReconnectPolicy()
    sock = None
    pending_success = False
    next_sample_log = 0.0
    try:
        collector = Collector()
        while True:
            if sock is None:
                push_srv.connected = False
                sock = connect(args.host, args.port, args.bind, policy, defer_success=True)
                pending_success = True
                next_t = time.monotonic()

            # 1. 优先把本地推图/切屏队列发出去（毫秒级响应）
            pushed_any = False
            while True:
                try:
                    item = push_srv.queue.get_nowait()
                except queue.Empty:
                    break
                if item[0] == "image":
                    payload_bytes, seq = build_image_frames(seq, item[1], item[2])
                else:
                    payload_bytes = build_mode_frame(seq, item[1])
                    seq = (seq + 1) & 0xFFFF
                try:
                    sock.sendall(payload_bytes)
                    pushed_any = True
                except OSError as e:
                    sock.close()
                    sock = None
                    push_srv.connected = False
                    time.sleep(policy.on_failure(e))
                    break
            if sock is None:
                continue

            now = time.monotonic()
            if now >= next_t or pending_success:
                try:
                    hw, sens = collector.sample()
                except (psutil.Error, OSError) as e:
                    if now >= next_sample_log:
                        log.warning("采样失败（%s），跳过本次采样", e)
                        next_sample_log = now + LOG_SUMMARY_S
                    time.sleep(args.interval)
                    next_t = time.monotonic()
                    continue
                next_sample_log = 0.0
                push_srv.latest_metrics = {
                    "ts": round(time.time(), 1),
                    "cpu_pct": round(hw.cpu_pct_x10 / 10.0, 1),
                    "cpu_temp_c": None if hw.cpu_temp_x10 == NO_CPU_TEMP else round(hw.cpu_temp_x10 / 10.0, 1),
                    "cpu_power_w": None if sens.cpu_power_x10 is None else round(sens.cpu_power_x10 / 10.0, 1),
                    "cpu_clock_mhz": None if sens.cpu_clock_mhz is None else round(sens.cpu_clock_mhz),
                    "mem_used_mb": hw.mem_used_mb,
                    "mem_total_mb": hw.mem_total_mb,
                    "gpu_pct": hw.gpu_pct,
                    "gpu_temp_c": None if hw.gpu_temp_c == NO_GPU_TEMP else hw.gpu_temp_c,
                    "gpu_power_w": None if sens.gpu_power_x10 is None else round(sens.gpu_power_x10 / 10.0, 1),
                    "gpu_clock_mhz": None if sens.gpu_clock_mhz is None else round(sens.gpu_clock_mhz),
                    "gpu_fan_pct": sens.gpu_fan_pct,
                    "vram_used_mb": hw.vram_used_mb,
                    "vram_total_mb": hw.vram_total_mb,
                    "net_rx_kbs": hw.net_rx_kbs,
                    "net_tx_kbs": hw.net_tx_kbs,
                }
                # 两帧一起发，板子通常一次 recv 收到，只重画一次
                frame = build_hw_frame(seq, hw) + build_sensors_frame(seq + 1, sens)
                try:
                    sock.sendall(frame)
                except OSError as e:
                    sock.close()
                    sock = None
                    push_srv.connected = False
                    time.sleep(policy.on_failure(e))
                    continue
                if pending_success:
                    policy.on_success(args.host, args.port)
                    pending_success = False
                    push_srv.connected = True
                if args.verbose:
                    log.info("seq=%d %s %s", seq, hw, sens)
                seq = (seq + 2) & 0xFFFF
                next_t += args.interval
                if time.monotonic() - next_t > args.interval:  # 刚重连过或电脑睡眠唤醒，节拍重置
                    next_t = time.monotonic()
            elif pushed_any and pending_success:
                policy.on_success(args.host, args.port)
                pending_success = False
                push_srv.connected = True

            # 等待下一个采样节拍，或被新的推图请求立刻唤醒
            wait_s = max(0.0, next_t - time.monotonic())
            push_srv.wake.wait(timeout=wait_s)
            push_srv.wake.clear()
    except KeyboardInterrupt:
        log.info("退出")
    finally:
        push_srv.stop()
        if sock is not None:
            sock.close()
        if collector is not None:
            collector.gpu.close()
        lock.close()


if __name__ == "__main__":
    main()
