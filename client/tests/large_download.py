"""Windows 隔离测试。4 GiB + 3 字节，实写实读，仅使用 127.0.0.1。"""
import sys
sys.dont_write_bytecode = True

import argparse
import hashlib
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import re
import secrets
import shutil
import ssl
import subprocess
from threading import Thread
import time
from uuid import uuid4
from zipfile import ZipFile

from run import CLIENT, ROOT, ZLIB_URL, ZLIB_SHA, get, msvc_environment
from protocol import TLS_URL, TLS_SHA

TOTAL = (4 << 30) + 3
CHUNK = 4 << 20
BREAK = (2 << 30) + 3 * CHUNK


def temporary(cache):
    if shutil.disk_usage(cache).free < 16 << 30:
        raise SystemExit("测试目录需要 16 GiB 可用空间")
    work = cache / ("dl-" + uuid4().hex[:16])
    work.mkdir()
    return work


def cleanup(cache, work):
    if work.resolve().parent != cache or not re.fullmatch(r"dl-[a-f0-9]{16}", work.name):
        raise RuntimeError("隔离目录变动，禁止清理")
    shutil.rmtree(work)


def build(cache, work, offline, https):
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    get(cache / "nlohmann/json.hpp", *lock["json.hpp"], offline)
    packages = [("zlib.zip", ZLIB_URL, ZLIB_SHA)]
    if https:
        packages.append(("mbed.zip", TLS_URL, TLS_SHA))
    for filename, url, checksum in packages:
        get(cache / filename, url, checksum, offline)
        with ZipFile(cache / filename) as archive:
            archive.extractall(work)
    env = msvc_environment()
    env["TMP"] = env["TEMP"] = str(work)
    cl = shutil.which("cl.exe", path=env["PATH"])
    zlib = work / "zlib-1.3.1"
    mini = zlib / "contrib/minizip"
    c = [*zlib.glob("*.c"), *(mini / (n + ".c") for n in ("ioapi", "zip", "unzip"))]
    cpp = [CLIENT / "source" / (n + ".cpp") for n in ("common", "archive", "engine")]
    libs = ["bcrypt.lib"]
    options = ["/nologo", "/utf-8", "/MP6", "/O2", "/D_CRT_SECURE_NO_WARNINGS",
               "/D_CRT_NONSTDC_NO_DEPRECATE", f"/I{zlib}", f"/I{mini.parent}"]
    if https:
        tls = work / "mbedtls-2.28.10"
        c.extend((tls / "library").glob("*.c"))
        cpp.extend(CLIENT / "source" / f"{name}.cpp" for name in ("content_plan", "api"))
        libs.extend(["ws2_32.lib", "advapi32.lib"])
        options.extend([f"/I{tls / 'include'}", "/DVAULT_TEST_HTTPS"])
    subprocess.run([cl, *options, "/c", *c], cwd=work, env=env, check=True)
    subprocess.run([cl, *options, "/EHsc", "/std:c++17", f"/I{cache}", f"/I{CLIENT / 'include'}",
                    *cpp, CLIENT / "tests/large_download.cpp", *work.glob("*.obj"),
                    *libs, "/Fe:large_download.exe"], cwd=work, env=env, check=True)


def payload(index):
    # Ordinal prefix distinguishes repeated or misplaced chunks. No source
    # file, sparse allocation, seek or resize is used to create the payload.
    n = min(CHUNK, TOTAL - CHUNK * index)
    return index.to_bytes(8, "little")[:n] + bytes(max(0, n - 8))


def source_hash():
    h = hashlib.sha256()
    for index in range((TOTAL + CHUNK - 1) // CHUNK):
        h.update(payload(index))
    return h.hexdigest()


def make_server(work, executable, expected, token):
    # -verify initializes credentials in an empty local directory and exits.
    # No Go service or pre-existing data directory is used.
    (work / "initial").write_text(secrets.token_hex(20), encoding="ascii")
    subprocess.run([executable, "-verify", "-data", "isolated-vault", "-ip", "127.0.0.1",
                    "-password-file", "initial"], check=True, cwd=work, timeout=20)
    cert = work / "isolated-vault/server.crt"
    pin = hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).hexdigest()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            start = self.server.transferred
            stop = min(start + CHUNK, TOTAL)
            etag = f'"{expected}"'
            if (self.path != "/api/v1/games/" + "1" * 32 + "/content" or start >= stop
                    or self.headers.get("Authorization") != f"Bearer {token}"
                    or self.headers.get("If-Range") != etag
                    or self.headers.get("Range") != f"bytes={start}-{stop-1}"):
                self.send_error(416)
                return
            self.send_response(206)
            self.send_header("ETag", etag)
            self.send_header("Content-Range", f"bytes {start}-{stop-1}/{TOTAL}")
            self.send_header("Content-Length", str(stop - start))
            self.end_headers()
            self.wfile.write(payload(start // CHUNK))
            self.server.transferred = stop
            self.server.requests += 1

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, work / "isolated-vault/server.key")
    http = HTTPServer(("127.0.0.1", 0), Handler)
    http.socket = ctx.wrap_socket(http.socket, server_side=True)
    http.transferred = http.requests = 0
    Thread(target=http.serve_forever, daemon=True).start()
    return http, pin


def allocation(path):
    # FileStandardInfo reports Windows allocation separately from file length.
    import ctypes
    import msvcrt
    import stat
    if path.stat().st_file_attributes & stat.FILE_ATTRIBUTE_SPARSE_FILE:
        raise RuntimeError("发现稀疏文件")
    info = ctypes.create_string_buffer(24)
    with path.open("rb") as f:
        handle = ctypes.c_void_p(msvcrt.get_osfhandle(f.fileno()))
        if not ctypes.windll.kernel32.GetFileInformationByHandleEx(handle, 1, info, len(info)):
            raise ctypes.WinError()
    return int.from_bytes(info.raw[:8], "little")


def exercise(work, executable):
    expected = source_hash()
    print("bytes", TOTAL, "expected SHA-256", expected, flush=True)
    marker = uuid4().hex
    folder = work / marker
    segments = folder / "segments"
    segments.mkdir(parents=True)
    (folder / "sentinel").write_text(marker, encoding="ascii")
    (segments / "other.part").write_bytes(b"preserve")
    token = secrets.token_hex(32)
    http, pin, port = None, "-", 0
    try:
        if executable:
            http, pin = make_server(work, executable, expected, token)
            port = http.server_port
        for phase in ("first", "resume", "check"):
            start = time.monotonic()
            subprocess.run([work / "large_download.exe"], cwd=folder,
                           input=f"{phase} {expected} {marker} {port} {pin} {token}\n",
                           text=True, timeout=240, check=True)
            print(f"{phase} {time.monotonic() - start:.2f}s", flush=True)
            if phase == "first" and http and http.transferred != BREAK:
                raise RuntimeError("首个进程退出时服务端偏移不符")
            if phase == "resume":
                parts = [segments / f"{expected}.{i}.part" for i in range(17)]
                sizes = [p.stat().st_size for p in parts]
                allocated = sum(allocation(p) for p in parts)
                if sizes != [256 << 20] * 16 + [3] or allocated < (4 << 30):
                    raise RuntimeError("分段大小或磁盘实际分配不符")
                print(f"17 normal files, disk allocation={allocated} bytes", flush=True)
        if list(segments.iterdir()) != [segments / "other.part"] or (segments / "other.part").read_bytes() != b"preserve":
            raise RuntimeError("清理范围不正确")
        if http and (http.transferred != TOTAL or http.requests != 1025):
            raise RuntimeError("服务端进度不符或存在多余请求")
        if http:
            print(f"HTTPS 206 responses={http.requests} payload={http.transferred}")
    finally:
        if http:
            http.shutdown()
            http.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--direct", action="store_true", help="仅测试磁盘分段，跳过本机 HTTPS")
    parser.add_argument("--server", type=Path, default=ROOT / "dist/test/switch-vault.exe")
    args = parser.parse_args()
    cache = args.cache.resolve()
    if not re.fullmatch(r"[a-zA-Z]:", cache.drive):
        raise SystemExit("需要本机缓存目录")
    if not args.direct and not args.server.is_file():
        raise SystemExit("请先构建 Windows 测试服务，或用 --direct 进行本地文件测试")
    cache.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    work = temporary(cache)
    try:
        build(cache, work, args.offline, not args.direct)
        print(f"MSVC build {time.monotonic() - start:.2f}s", flush=True)
        exercise(work, None if args.direct else args.server.resolve())
    finally:
        cleanup(cache, work)
    print(f"PASS Windows isolated {'direct' if args.direct else 'loopback TLS'}, clean, {time.monotonic()-start:.2f}s")
