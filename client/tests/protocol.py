"""Build the native network code with MSVC and test against a new local Go service."""
import argparse
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import time
from uuid import uuid4
from zipfile import ZipFile, ZIP_DEFLATED

from run import get, msvc_environment, CLIENT, ROOT, ZLIB_URL, ZLIB_SHA

TLS_URL = "https://codeload.github.com/Mbed-TLS/mbedtls/zip/refs/tags/v2.28.10"
TLS_SHA = "1f590b9496376bd08c274e8dae116a203e1cac6a74ef1e3d6571c5d04d99917e"


def build(cache, work, offline):
    env = msvc_environment()
    env["TMP"] = env["TEMP"] = str(work)
    cl = shutil.which("cl.exe", path=env["PATH"])
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    get(cache / "nlohmann/json.hpp", *lock["json.hpp"], offline)
    for name, url, sha in [("zlib.zip", ZLIB_URL, ZLIB_SHA), ("mbed.zip", TLS_URL, TLS_SHA)]:
        get(cache / name, url, sha, offline)
        with ZipFile(cache / name) as z:
            z.extractall(work)
    zlib = work / "zlib-1.3.1"
    contrib = zlib / "contrib"
    mbed = work / "mbedtls-2.28.10"
    sources = list(zlib.glob("*.c")) + [contrib / "minizip" / (n + ".c") for n in ("ioapi","zip","unzip")]
    sources += list((mbed / "library").glob("*.c"))
    cpp = [CLIENT / "source" / (n + ".cpp") for n in ("common","archive","engine","content_plan","api")]
    cpp.append(CLIENT / "tests/protocol.cpp")
    flags = ["/nologo", "/utf-8", "/MP4", "/Od", "/D_CRT_SECURE_NO_WARNINGS",
             "/D_CRT_NONSTDC_NO_DEPRECATE", "/I" + str(zlib), "/I" + str(contrib),
             "/I" + str(mbed / "include")]
    subprocess.run([cl, *flags, "/c", *sources], cwd=work, env=env, check=True)
    subprocess.run([cl, *flags, "/EHsc", "/std:c++17", "/I" + str(cache),
                    "/I" + str(CLIENT / "include"), *cpp, *work.glob("*.obj"),
                    "bcrypt.lib", "ws2_32.lib", "advapi32.lib", "/Fe:protocol.exe"],
                   cwd=work, env=env, check=True)


def synthetic_transfer():
    # Non-executable data only. This exercises the parser and Range API on a
    # temporary loopback instance, never an installed or paired Switch.
    files = []
    xml = "<ContentMeta><Type>Application</Type><Id>0x0100000000123000</Id><Version>5</Version>"
    for i, kind in enumerate(("Meta", "Program", "Control")):
        blob = bytes([i]) * (4096 if i != 1 else 256 * 1024)
        digest = hashlib.sha256(blob).hexdigest()
        name = digest[:32] + (".cnmt.nca" if i == 0 else ".nca")
        files.append((name, blob))
        xml += (f"<Content><Id>{digest[:32]}</Id><Type>{kind}</Type>"
                f"<Size>{len(blob)}</Size><Hash>{digest}</Hash></Content>")
    files.append(("test.cnmt.xml", (xml + "</ContentMeta>").encode()))
    table = names = payload = b""
    for name, blob in files:
        table += struct.pack("<QQII", len(payload), len(blob), len(names), 0)
        names += name.encode() + b"\0"
        payload += blob
    return struct.pack("<4sIII", b"PFS0", len(files), len(names), 0) + table + names + payload


def coordinate(port, directory, password, executable):
    certificate = directory / "vault/server.crt"
    ssl_context = ssl.create_default_context(cafile=str(certificate))
    fingerprint = hashlib.sha256(ssl.PEM_cert_to_DER_cert(certificate.read_text())).hexdigest()
    cookie = ""

    def request(method, route, body=None, status=200, **headers):
        nonlocal cookie
        conn = http.client.HTTPSConnection("127.0.0.1", port, context=ssl_context, timeout=10)
        headers.update({"Cookie": cookie, "Origin": f"https://127.0.0.1:{port}"})
        if isinstance(body, dict):
            body = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
        try:
            conn.request(method, "/api/v1/" + route, body=body, headers=headers)
            reply = conn.getresponse()
            if reply.getheader("Set-Cookie"):
                cookie = reply.getheader("Set-Cookie").split(";")[0]
            data = reply.read()
            if reply.status != status:
                raise RuntimeError(f"{method} {route} unexpected status {reply.status}")
            return json.loads(data)
        finally:
            conn.close()

    request("POST", "sessions", {"password": password})
    blob = synthetic_transfer()
    pending = request("POST", "uploads", {"name": "isolated.nsp", "size": len(blob),
                                          "sha256": hashlib.sha256(blob).hexdigest()})
    upload = "uploads/" + pending["id"]
    request("PATCH", upload, blob, **{"Upload-Offset": "0", "Content-Type": "application/offset+octet-stream"})
    game = "games/" + request("POST", upload + "/complete")["id"]
    request("PATCH", game, {"published": True})

    def submit_external():
        saves = request("GET", "saves")
        if len(saves) != 3 or not saves[0]["protected"]:
            raise RuntimeError("保护点数目错误")
        request("DELETE", "saves/" + saves[0]["id"], status=409)
        buf = io.BytesIO()
        with ZipFile(buf, "w", compression=ZIP_DEFLATED) as z:
            z.writestr("slot/进度", "browser")
            z.writestr("empty/", b"")
        multipart = (b'--vault\r\nContent-Disposition: form-data; name="file"; filename="external.zip"\r\n'
                     b'Content-Type: application/zip\r\n\r\n' + buf.getvalue() + b'\r\n--vault--\r\n')
        preview = request("POST", "save-previews", multipart,
                          **{"Content-Type": "multipart/form-data; boundary=vault"})
        request("POST", f"save-previews/{preview['id']}/commit",
                {"profileId": saves[0]["profileId"], "titleId": saves[0]["titleId"], "note": "external"},
                **{"Idempotency-Key": uuid4().hex})
        request("PATCH", game, {"published": False})

    code = request("POST", "pairing-codes")["code"]
    with socket.socket() as closed_port, subprocess.Popen([executable], cwd=directory, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True, encoding="utf-8") as client:
        try:
            # Reserve an unused local port without listening. Never probe another device.
            closed_port.bind(("127.0.0.1", 0))
            client.stdin.write(f"{port} {fingerprint} {code} {closed_port.getsockname()[1]}\n")
            client.stdin.flush()
            for line in client.stdout:
                if line.strip() == "CHECK_ADMIN":
                    submit_external()
                elif line.strip() == "CHECK_REVOKE":
                    devices = request("GET", "devices")
                    request("DELETE", "devices/" + devices[0]["id"])
                else:
                    print(line.rstrip(), flush=True)
                    continue
                client.stdin.write("continue\n")
                client.stdin.flush()
            if client.wait(timeout=30):
                raise RuntimeError("原生协议联调失败")
        finally:
            if client.poll() is None:
                client.terminate()


def exercise(work, server):
    directory = work / ("isolated-" + uuid4().hex)
    directory.mkdir()
    for folder in ("local", "progress/slot", "progress/empty", "journal"):
        (directory / folder).mkdir(parents=True)
    (directory / "local/old").write_bytes(b"obsolete")
    (directory / "progress/slot/进度").write_bytes(secrets.token_bytes(128*1024))
    (directory / "progress/empty.bin").touch()
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    password = secrets.token_hex(18)
    (directory / "password").write_text(password, encoding="ascii")
    with subprocess.Popen([server, "-ip", "127.0.0.1", "-listen", f"127.0.0.1:{port}",
                           "-data", "vault", "-password-file", "password"],
                          cwd=directory, stderr=subprocess.DEVNULL) as proc:
        try:
            for _ in range(120):
                if proc.poll() is not None:
                    raise RuntimeError("Go 服务未启动")
                if (directory / "vault/server.crt").exists():
                    try:
                        coordinate(port, directory, password, work / "protocol.exe")
                        break
                    except ConnectionRefusedError:
                        pass
                time.sleep(0.1)
            else:
                raise RuntimeError("Go 服务启动超时")
        finally:
            proc.terminate()
            proc.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    cache = args.cache.resolve()
    work = cache / ("tls-" + uuid4().hex)
    work.mkdir(parents=True)
    try:
        build(cache, work, args.offline)
        exercise(work, args.server.resolve())
    finally:
        if work.resolve().parent != cache:
            raise RuntimeError("临时测试路径发生变化，已停止清理")
        shutil.rmtree(work)


if __name__ == "__main__":
    main()

