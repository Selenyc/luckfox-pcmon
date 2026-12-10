"""sender 的离线测试：重连退避、日志节流、启动参数、本机推图 HTTP 接口。

不连板子，也不连真的硬件；HTTP 那组会在本机 127.0.0.1 上临时起一个口。

python -m unittest test_backoff_offline -v
"""
import http.client
import json
import logging
import os
import socket
import time
import unittest
from unittest.mock import Mock, call, patch

import sender


def without_pcmon_env():
    """去掉 PCMON_* 环境变量，让测试只验证参数默认值"""
    env = {k: v for k, v in os.environ.items() if not k.startswith("PCMON_")}
    return patch.dict(os.environ, env, clear=True)


def free_port():
    s = socket.socket()
    try:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]
    finally:
        s.close()


def request(port, method, path, body=b"", headers=None, content_length=None):
    """发一个请求，返回 (状态码, JSON)。content_length 给了就按原样发，不让 http.client 纠正。"""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        conn.putrequest(method, path)
        for k, v in (headers or {}).items():
            conn.putheader(k, v)
        if content_length is not None:
            conn.putheader("Content-Length", content_length)
        elif body:
            conn.putheader("Content-Length", str(len(body)))
        conn.endheaders(body)
        resp = conn.getresponse()
        raw = resp.read()
        return resp.status, json.loads(raw) if raw else None
    finally:
        conn.close()


class FakeClock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t


class ListHandler(logging.Handler):
    def __init__(self):
        super().__init__()
        self.msgs = []

    def emit(self, record):
        self.msgs.append(record.getMessage())


def make_logger():
    lg = logging.getLogger("test_backoff_%d" % id(object()))
    lg.propagate = False
    lg.setLevel(logging.INFO)
    h = ListHandler()
    lg.addHandler(h)
    return lg, h.msgs


def err(code=10049):
    e = OSError(code, "地址无效")
    e.winerror = code
    return e


class FakeSock:
    def setsockopt(self, *a):
        pass

    def settimeout(self, t):
        pass


class BackoffTest(unittest.TestCase):
    def setUp(self):
        self.clock = FakeClock()
        self.lg, self.msgs = make_logger()
        self.p = sender.ReconnectPolicy(self.lg, self.clock)

    def fail(self, e=None):
        w = self.p.on_failure(e or err())
        self.clock.t += w
        return w

    def test_curve(self):
        self.assertEqual([self.fail() for _ in range(7)], [5, 10, 20, 40, 60, 60, 60])

    def test_reset_after_success(self):
        for _ in range(5):
            self.fail()
        self.p.on_success("h", 1)
        self.assertEqual(self.fail(), 5)
        self.assertEqual(self.fail(), 10)

    def test_success_log_keeps_outage_info(self):
        for _ in range(3):
            self.fail()
        self.p.on_success("h", 9000)
        self.assertIn("失败 3 次", self.msgs[-1])
        self.assertIn("历时 35 秒", self.msgs[-1])

    def test_throttle_same_error(self):
        # 30 小时持续同一错误
        n = 0
        while self.clock.t < 1000 + 30 * 3600:
            self.fail()
            n += 1
        self.assertGreater(n, 1700)
        # 首条 + 每 10 分钟一条 ≈ 181 条，远小于失败次数
        self.assertLessEqual(len(self.msgs), 30 * 6 + 2)
        self.assertIn("连接失败", self.msgs[0])
        self.assertTrue(all("仍连接失败" in m for m in self.msgs[1:]))
        self.assertEqual(self.p.fail_count, n)

    def test_no_log_within_10min(self):
        for _ in range(9):  # 5+10+20+40+60*5 = 375 秒 < 600
            self.fail()
        self.assertEqual(len(self.msgs), 1)

    def test_error_change_logs_immediately(self):
        self.fail(err(10049))
        self.fail(err(10049))
        self.fail(err(10061))
        self.assertEqual(len(self.msgs), 2)
        self.assertIn("错误变化", self.msgs[1])
        self.assertIn("省略 1 次", self.msgs[1])
        # 错误变化不复位退避
        self.assertEqual(self.p.delay, 40)

    def test_timeout_vs_oserror_distinct(self):
        self.fail(err(10049))
        self.fail(TimeoutError("timed out"))
        self.assertEqual(len(self.msgs), 2)


class SenderLoopTest(unittest.TestCase):
    def test_sampling_recovery_and_send_backoff(self):
        lock, collector = Mock(), Mock()
        sample = sender.HwStatus(), sender.Sensors()
        collector.sample.side_effect = [OSError(), OSError(), sample, sample, sample, KeyboardInterrupt()]
        sockets = [Mock() for _ in range(3)]
        for sock in sockets[:2]:
            sock.sendall.side_effect = ConnectionResetError()
        with (without_pcmon_env(),
              patch.object(sender.sys, "argv", ["sender.py"]),
              patch.object(sender, "single_instance_lock", return_value=lock),
              patch.object(sender, "setup_logging"), patch.object(sender, "log") as logger,
              patch.object(sender, "Collector", return_value=collector),
              patch.object(sender, "connect", side_effect=sockets) as connect_mock,
              patch.object(sender.time, "sleep") as sleep):
            sender.main()
        self.assertEqual(connect_mock.call_count, 3)
        self.assertEqual(sleep.call_args_list[:4], [call(1), call(1), call(5), call(10)])
        logger.warning.assert_called_once()
        sockets[-1].sendall.assert_called_once_with(
            sender.build_hw_frame(0, sample[0]) + sender.build_sensors_frame(1, sample[1]))
        for sock in sockets:
            sock.close.assert_called_once()
        collector.gpu.close.assert_called_once()
        lock.close.assert_called_once()

    def test_gpu_optional_power_and_lost_handle(self):
        nvml = Mock()
        nvml.NVMLError = RuntimeError
        nvml.NVMLError_NotSupported = NotImplementedError
        nvml.nvmlDeviceGetPowerUsage.side_effect = NotImplementedError
        nvml.nvmlDeviceGetUtilizationRates.return_value.gpu = 20
        nvml.nvmlDeviceGetTemperature.return_value = 50
        nvml.nvmlDeviceGetMemoryInfo.return_value = Mock(used=1 << 20, total=2 << 20)
        nvml.nvmlDeviceGetClockInfo.return_value = 1200
        nvml.nvmlDeviceGetFanSpeed.return_value = 30
        with patch.object(sender, "pynvml", nvml), patch.object(sender.time, "monotonic", return_value=100):
            gpu = sender.GpuReader()
            self.assertEqual(gpu.read(), ((20, 50, 1, 2), (None, 1200, 30)))
            nvml.nvmlDeviceGetTemperature.side_effect = RuntimeError
            with self.assertLogs(sender.log, level="WARNING"):
                gpu.read()
            nvml.nvmlShutdown.assert_called_once()
            self.assertIsNone(gpu.handle)
            gpu.read()
            nvml.nvmlInit.assert_called_once()


class ConnectTest(unittest.TestCase):
    def test_socket_setup_failure_closes_before_retry(self):
        failed = Mock()
        failed.settimeout.side_effect = OSError()
        good = Mock()
        sleep = Mock()
        result = sender.connect("host", 9000, "", sleep=sleep, create=Mock(side_effect=[failed, good]))
        self.assertIs(result, good)
        failed.close.assert_called_once()
        sleep.assert_called_once_with(5)

    def test_connect_loop_with_fakes(self):
        clock = FakeClock()
        lg, msgs = make_logger()
        sleeps = []
        results = [err(), err(), err(), FakeSock()]

        def create(addr, timeout, source_address):
            self.assertEqual(source_address, ("172.32.0.100", 0))
            r = results.pop(0)
            if isinstance(r, Exception):
                raise r
            return r

        def sleep(s):
            sleeps.append(s)
            clock.t += s

        p = sender.ReconnectPolicy(lg, clock)
        s = sender.connect("172.32.0.93", 9000, "172.32.0.100", policy=p, sleep=sleep, create=create)
        self.assertIsInstance(s, FakeSock)
        self.assertEqual(sleeps, [5, 10, 20])
        self.assertEqual(len(msgs), 2)  # 首次失败 + 已连接
        self.assertIn("已连接", msgs[-1])
        self.assertEqual(p.delay, 5)
        self.assertEqual(p.fail_count, 0)

    def test_default_no_bind_means_no_source_address(self):
        # 默认不绑定：别的机器没有 172.32.0.100 这块网卡，绑了会直接 WinError 10049
        seen = []

        def create(addr, timeout, source_address):
            seen.append(source_address)
            return FakeSock()

        s = sender.connect("172.32.0.93", 9000, "", create=create)
        self.assertIsInstance(s, FakeSock)
        self.assertEqual(seen, [None])


class ArgDefaultsTest(unittest.TestCase):
    """--host / --bind / --api-token / --enable-http 的默认值和 PCMON_* 环境变量"""

    def run_main(self, env, argv=("sender.py",)):
        lock, collector = Mock(), Mock()
        collector.sample.side_effect = KeyboardInterrupt()
        push = Mock()
        push.queue.get_nowait.side_effect = sender.queue.Empty  # 推图队列是空的
        with (without_pcmon_env(), patch.dict(os.environ, env),
              patch.object(sender.sys, "argv", list(argv)),
              patch.object(sender, "single_instance_lock", return_value=lock),
              patch.object(sender, "setup_logging"),
              patch.object(sender, "Collector", return_value=collector),
              patch.object(sender, "LocalPushServer", return_value=push) as push_cls,
              patch.object(sender, "connect", return_value=Mock()) as connect_mock):
            sender.main()
        return connect_mock, push_cls

    def test_defaults(self):
        connect_mock, push_cls = self.run_main({})
        self.assertEqual(connect_mock.call_args[0][:3], ("172.32.0.93", 9000, ""))
        # 本机 HTTP 接口默认关闭
        push_cls.assert_called_once_with(sender.DEFAULT_API_PORT, "", enabled=False)

    def test_env_override(self):
        connect_mock, push_cls = self.run_main({
            "PCMON_HOST": "10.0.0.5", "PCMON_BIND": "172.32.0.100", "PCMON_API_TOKEN": "s3cret"})
        self.assertEqual(connect_mock.call_args[0][:3], ("10.0.0.5", 9000, "172.32.0.100"))
        push_cls.assert_called_once_with(sender.DEFAULT_API_PORT, "s3cret", enabled=False)

    def test_http_off_unless_asked_for(self):
        for env, argv in (({}, ("sender.py",)),
                          ({"PCMON_ENABLE_HTTP": "0"}, ("sender.py",)),
                          ({"PCMON_ENABLE_HTTP": "no"}, ("sender.py",)),
                          ({}, ("sender.py", "--api-port", "9002"))):
            with self.subTest(env=env, argv=argv):
                _, push_cls = self.run_main(env, argv)
                self.assertIs(push_cls.call_args.kwargs["enabled"], False)

    def test_http_enabled_by_flag_or_env(self):
        _, push_cls = self.run_main({}, ("sender.py", "--enable-http"))
        self.assertIs(push_cls.call_args.kwargs["enabled"], True)
        _, push_cls = self.run_main({"PCMON_ENABLE_HTTP": "1"})
        self.assertIs(push_cls.call_args.kwargs["enabled"], True)


class LocalPushServerDefaultOffTest(unittest.TestCase):
    """本机推图接口默认不监听：只有显式开启才占端口"""

    def test_not_listening_by_default(self):
        port = free_port()
        srv = sender.LocalPushServer(port)
        srv.start()
        self.addCleanup(srv.stop)
        self.assertIsNone(srv._httpd, "默认不应该起 HTTP 服务")
        with self.assertRaises(OSError):
            socket.create_connection(("127.0.0.1", port), timeout=2).close()

    def test_enabled_but_port_zero_stays_off(self):
        srv = sender.LocalPushServer(0, enabled=True)
        srv.start()
        self.addCleanup(srv.stop)
        self.assertIsNone(srv._httpd)


class LocalPushApiTest(unittest.TestCase):
    """本机推图接口（显式开启后）：鉴权、参数不是整数时回 400、请求体上限、超时"""

    def start(self, token=""):
        srv = sender.LocalPushServer(free_port(), token, enabled=True)
        srv.start()
        self.addCleanup(srv.stop)
        self.assertIsNotNone(srv._httpd, "本地接口没起来")
        return srv, srv._httpd.server_address[1]

    def test_no_token_means_open(self):
        srv, port = self.start()
        status, body = request(port, "GET", "/health")
        self.assertEqual((status, body["ok"]), (200, True))

    def test_token_required(self):
        srv, port = self.start("s3cret")
        self.assertEqual(request(port, "GET", "/health")[0], 401)
        self.assertEqual(request(port, "POST", "/mode?mode=1")[0], 401)
        self.assertEqual(request(port, "GET", "/health", headers={"X-API-Token": "wrong"})[0], 401)
        self.assertEqual(request(port, "GET", "/health", headers={"X-API-Token": "s3cret"})[0], 200)
        self.assertEqual(
            request(port, "GET", "/health", headers={"Authorization": "Bearer s3cret"})[0], 200)
        self.assertTrue(srv.queue.empty())

    def test_mode_and_image_happy_path(self):
        srv, port = self.start()
        status, body = request(port, "POST", "/mode?mode=1")
        self.assertEqual((status, body["mode"]), (200, 1))
        self.assertEqual(srv.queue.get_nowait(), ("mode", 1))
        status, body = request(port, "POST", "/image?hold=5", body=b"\x00" * sender.IMG_FRAME_BYTES)
        self.assertEqual((status, body["hold"]), (200, 5))
        kind, data, hold = srv.queue.get_nowait()
        self.assertEqual((kind, len(data), hold), ("image", sender.IMG_FRAME_BYTES, 5))

    def test_non_integer_arguments_return_400(self):
        srv, port = self.start()
        self.assertEqual(request(port, "POST", "/mode?mode=abc")[0], 400)
        self.assertEqual(request(port, "POST", "/mode?mode=1.5")[0], 400)
        self.assertEqual(
            request(port, "POST", "/image?hold=abc", body=b"\x00" * sender.IMG_FRAME_BYTES)[0], 400)
        self.assertEqual(request(port, "POST", "/mode", content_length="abc")[0], 400)
        self.assertEqual(request(port, "POST", "/mode", content_length="-1")[0], 400)
        self.assertEqual(request(port, "POST", "/image", content_length="10")[0], 400)
        self.assertEqual(request(port, "GET", "/nope")[0], 404)
        self.assertTrue(srv.queue.empty(), "参数不对的请求不应该进队列")

    def test_oversized_content_length_rejected(self):
        # Content-Length 再大也不读进内存：直接 413 并断开
        srv, port = self.start()
        huge = str(sender.MAX_BODY_BYTES + 1)
        for path in ("/mode?mode=1", "/image?hold=5"):
            with self.subTest(path=path):
                status, body = request(port, "POST", path, content_length=huge)
                self.assertEqual(status, 413)
                self.assertIs(body["ok"], False)
        self.assertTrue(srv.queue.empty(), "超长请求不应该进队列")

    def test_handler_socket_timeout_is_set(self):
        srv, _ = self.start()
        self.assertEqual(srv._httpd.RequestHandlerClass.timeout, sender.HTTP_TIMEOUT_S)
        self.assertEqual(sender.HTTP_TIMEOUT_S, 5)

    def test_slow_client_is_dropped_by_timeout(self):
        # 只发请求头、不发请求体：服务端不能一直挂着等，超时后回 408 并断开
        with patch.object(sender, "HTTP_TIMEOUT_S", 0.5):
            srv, port = self.start()
        s = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.addCleanup(s.close)
        s.sendall(b"POST /image HTTP/1.0\r\nContent-Length: %d\r\n\r\n" % sender.IMG_FRAME_BYTES)
        started = time.monotonic()
        data = s.recv(4096)
        elapsed = time.monotonic() - started
        self.assertIn(b"408", data.split(b"\r\n", 1)[0])
        self.assertLess(elapsed, 5, "应该在超时后很快断开，而不是一直等")
        self.assertTrue(srv.queue.empty())


if __name__ == "__main__":
    unittest.main(verbosity=2)
