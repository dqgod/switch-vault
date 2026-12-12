"""S3-04 专用回环服务。仅启动脚本创建的新实例，凭据不会写入测试输出。"""
from hashlib import sha256
import http.client
import json
import secrets
import socket
import ssl
import subprocess
import time
from zipfile import ZipFile

from run import CLIENT, get
from protocol import TLS_SHA, TLS_URL


def include_reports(work):
    """用 app.cpp 的原函数测试结果入队、上传与确认清队，不在测试中重写流程。"""
    source = (CLIENT / "source/app.cpp").read_text(encoding="utf-8")

    def function(begin, end):
        start = source.index(begin)
        return source[start:source.index(end, start)]

    fixture = """#include "api.hpp"
#include "reports.hpp"
#include <atomic>
namespace sv {
struct App {
    Api api{};
    string deviceId;
    Journal outbox{"state/reports"};
    void syncReports();
    void report(const Json&,const string&);
};
"""
    fixture += function("Json uploadReports(", "Json fetchVersions(")
    fixture += function("void App::syncReports()", "void App::invalidateCheck()")
    fixture += function("void App::report(", "void App::backup()")
    (work / "recovery_reports.inc").write_text(fixture + "\n}\n", encoding="utf-8")


def with_https(cache, work, c, cpp, flags, libraries):
    get(cache / "mbed.zip", TLS_URL, TLS_SHA, offline=True)
    with ZipFile(cache / "mbed.zip") as archive:
        archive.extractall(work)
    mbed = work / "mbedtls-2.28.10"
    c.extend((mbed / "library").glob("*.c"))
    cpp.extend(CLIENT / "source" / (name + ".cpp") for name in ("api", "content_plan"))
    flags.extend(["/DSV_RECONNECT", f"/I{mbed / 'include'}", f"/I{work}"])
    libraries.extend(["ws2_32.lib", "advapi32.lib"])
    include_reports(work)


class LoopbackVault:
    def __init__(self, work, executable):
        self.root = work / "temporary-server"
        self.root.mkdir()
        self.executable = executable
        self.proc = None
        self.cookie = ""
        self.password = secrets.token_hex(20)
        # 先在新的空目录生成证书，之后只信任这一份证书。
        initial = self.root / "initial"
        initial.write_text(self.password, encoding="ascii")
        try:
            subprocess.run([executable, "-verify", "-data", "vault", "-ip", "127.0.0.1",
                            "-password-file", "initial"], cwd=self.root, check=True, timeout=20,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        finally:
            initial.unlink(missing_ok=True)
        cert = self.root / "vault/server.crt"
        self.pin = sha256(ssl.PEM_cert_to_DER_cert(cert.read_text("ascii"))).hexdigest()
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        self.context.load_verify_locations(cafile=str(cert))
        with socket.socket() as reserved:
            reserved.bind(("127.0.0.1", 0))
            self.port = reserved.getsockname()[1]

    def request(self, method, route, body=None):
        if self.proc is None or self.proc.poll() is not None:
            raise RuntimeError("本次测试服务未运行")
        conn = http.client.HTTPSConnection("127.0.0.1", self.port, timeout=5, context=self.context)
        try:
            headers = {"Content-Type": "application/json", "Origin": f"https://127.0.0.1:{self.port}"}
            if self.cookie:
                headers["Cookie"] = self.cookie
            conn.request(method, "/api/v1/" + route, json.dumps(body) if body is not None else None, headers)
            response = conn.getresponse()
            if response.status != 200:
                raise RuntimeError(f"隔离服务返回 HTTP {response.status}")
            if response.getheader("Set-Cookie"):
                self.cookie = response.getheader("Set-Cookie").split(";", 1)[0]
            return json.loads(response.read())
        finally:
            conn.close()

    def start(self):
        if self.proc is not None:
            raise RuntimeError("隔离服务尚未停止")
        self.cookie = ""
        self.proc = subprocess.Popen([self.executable, "-ip", "127.0.0.1", "-listen",
                                      f"127.0.0.1:{self.port}", "-data", "vault"], cwd=self.root,
                                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(80):
            try:
                health = self.request("GET", "health")
                break
            except ConnectionRefusedError:
                time.sleep(0.05)
        else:
            raise RuntimeError("隔离服务启动超时")
        if health["fingerprint"] != self.pin:
            raise RuntimeError("本机临时服务证书身份错误")
        self.request("POST", "sessions", {"password": self.password})

    def provision(self):
        self.code = self.request("POST", "pairing-codes")["code"]
        device = self.request("POST", "devices/pair", {"code": self.code, "name": "离线恢复测试机"})
        profile = self.request("POST", "profiles", {"name": "隔离档案"})["id"]
        self.request("PUT", f"profiles/{profile}/devices/{device['id']}")
        return {"port": self.port, "pin": self.pin, "device": device["id"],
                "profile": profile, "token": device["token"]}

    def stop(self):
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
            self.proc.wait(timeout=10)
            self.proc = None
