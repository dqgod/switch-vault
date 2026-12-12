"""Build the native network code with MSVC and test against a new local Go service."""
import argparse
from datetime import datetime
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

# 同一游戏、同一路径、同样大小，实际进度字节不同。校验不能只比较备注或 ZIP 文件名。
S1_TITLE = "010000000000D000"
S1_PROGRESS = {
    "s1-a1": ("甲进城前", 1, b"player-a/checkpoint-01"),
    "s1-a2": ("甲结局一", 2, b"player-a/checkpoint-02"),
    "s1-b1": ("乙山路中", 1, b"player-b/checkpoint-03"),
}


def rename_same_device_profiles(request, directory, device):
    route = f"saves?titleId={S1_TITLE}&saveType=account"
    before = request("GET", route)
    saves = {row["note"]: row for row in before}
    if len(before) != 3 or set(saves) != {note for note, _, _ in S1_PROGRESS.values()}:
        raise RuntimeError("S1-01 三份合成存档的备注或数量不符")
    a, b = saves["甲进城前"]["profileId"], saves["乙山路中"]["profileId"]
    if a == b or saves["甲结局一"]["profileId"] != a:
        raise RuntimeError("S1-01 同名档案归属错误")
    profiles = [p for p in request("GET", "profiles") if p["name"] == "同名测试玩家"]
    if {p["id"] for p in profiles} != {a, b} or any(p["deviceIds"] != [device["id"]] for p in profiles):
        raise RuntimeError("S1-01 两个同名档案应当仅由同一设备持有")

    # 原生客户端会在发送前检查绑定。再单独核对服务器对错选档案的拒绝结果。
    # 仅本次隔离设备凭据，不附加管理员会话。
    fields = {"profileId": b, "userId": hashlib.sha256(b"s1-local-a").hexdigest(),
              "titleId": S1_TITLE, "note": "甲进城前", "title": "合成进度测试"}
    parts = [f'--s1\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode()
             for k, v in fields.items()]
    parts += [b'--s1\r\nContent-Disposition: form-data; name="file"; filename="s1.zip"\r\n\r\n',
              (directory / "s1-a1.zip").read_bytes(), b"\r\n--s1--\r\n"]
    denied = request("POST", "saves", b"".join(parts), status=403,
                     **{"Authorization": "Bearer " + device["token"], "Idempotency-Key": uuid4().hex,
                        "Content-Type": "multipart/form-data; boundary=s1"})
    if denied["code"] != "forbidden":
        raise RuntimeError("S1-01 错档案写入没有触发授权拒绝")
    request("PATCH", f"profiles/{a}", {"name": "已改名玩家甲"})
    request("PATCH", f"profiles/{b}", {"name": "已改名玩家乙"})
    if request("GET", route) != before:
        raise RuntimeError("S1-01 拒绝错档案写入或改名后记录发生变化")
    return saves


def verify_same_device_archives(directory, saves, device_id):
    if len({v["archiveSha256"] for v in saves.values()}) != 3 or len({v["id"] for v in saves.values()}) != 3:
        raise RuntimeError("S1-01 存档编号或 ZIP 摘要重复")
    for key, (note, version, expected) in S1_PROGRESS.items():
        row = saves[note]
        data = (directory / (key + "-received.zip")).read_bytes()
        if (row["deviceId"] != device_id or row["version"] != version or
                row["archiveSha256"] != hashlib.sha256(data).hexdigest() or
                data != (directory / (key + ".zip")).read_bytes()):
            raise RuntimeError("S1-01 版本编号、来源或完整 ZIP 不符")
        with ZipFile(io.BytesIO(data)) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            if (manifest["note"] != note or manifest["titleId"] != S1_TITLE or
                    archive.read("save/slot/进度.dat") != expected):
                raise RuntimeError("S1-01 清单或实际进度内容不符")
    print("OK S1-01 server denied mismatched profile, 3 distinct ZIP hashes and payloads verified", flush=True)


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


def check_rotated_tls(client, directory, original_pin):
    # 只完成第二个回环端点的 TLS 握手。不得打印或落盘任何请求内容。
    cert = directory / "alternate/server.crt"
    if hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text("ascii"))).hexdigest() == original_pin:
        raise RuntimeError("第二端点意外复用了原始证书")
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, directory / "alternate/server.key")
    with socket.socket() as endpoint:
        endpoint.bind(("127.0.0.1", 0))
        endpoint.listen(1)
        endpoint.settimeout(10)
        client.stdin.write(f"{endpoint.getsockname()[1]}\n")
        client.stdin.flush()
        conn, _ = endpoint.accept()
        with conn:
            conn.settimeout(10)
            with context.wrap_socket(conn, server_side=True) as tls:
                if not tls.version():
                    raise RuntimeError("第二端点没有完成 TLS 握手")
                # 必须读到 EOF。超时、握手错误和任一应用字节都不能算成功。
                if tls.recv(1) != b"":
                    raise RuntimeError("原生客户端向证书不一致的端点发送了应用数据")
    print("OK changed certificate: TLS handshake completed, zero HTTP bytes received", flush=True)


def coordinate(port, directory, password, executable, build_while_expiring=None):
    certificate = directory / "vault/server.crt"
    ssl_context = ssl.create_default_context(cafile=str(certificate))
    fingerprint = hashlib.sha256(ssl.PEM_cert_to_DER_cert(certificate.read_text())).hexdigest()
    cookie = ""

    def request(method, route, body=None, status=200, **headers):
        nonlocal cookie
        conn = http.client.HTTPSConnection("127.0.0.1", port, context=ssl_context, timeout=10)
        headers["Origin"] = f"https://127.0.0.1:{port}"
        if "Authorization" not in headers:
            headers["Cookie"] = cookie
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

    issued = request("POST", "pairing-codes")
    code = issued["code"]
    check_expiry = build_while_expiring is not None
    if check_expiry:
        # 过期时间只存在服务进程内。让正式服务自然到期，不改时钟或数据库。
        deadline = datetime.fromisoformat(issued["expiresAt"].replace("Z", "+00:00")).timestamp()
        if not 295 <= deadline - time.time() <= 301:
            raise RuntimeError("隔离配对有效期不符合五分钟约定")
        print("C1-02 waiting for natural expiry, compiling native test during the wait", flush=True)
        build_while_expiring()
        time.sleep(max(0, deadline - time.time() + 0.2))
    with socket.socket() as closed_port, subprocess.Popen([executable], cwd=directory, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True, encoding="utf-8") as client:
        try:
            # Reserve an unused local port without listening. Never probe another device.
            closed_port.bind(("127.0.0.1", 0))
            client.stdin.write(f"{port} {fingerprint} {code} {closed_port.getsockname()[1]} {int(check_expiry)}\n")
            client.stdin.flush()
            checked_rotation = False
            checked_expiry = False
            same_device_saves = None
            for line in client.stdout:
                if line.strip() == "CHECK_EXPIRED_PAIR":
                    if not check_expiry or checked_expiry or request("GET", "devices"):
                        raise RuntimeError("已过期的配对码未被正确拒绝")
                    if not any(r["action"] == "POST devices/pair" and r["status"] == 403
                               for r in request("GET", "logs")):
                        raise RuntimeError("缺少过期配对的 HTTP 403 审计记录")
                    checked_expiry = True
                    client.stdin.write(request("POST", "pairing-codes")["code"] + "\n")
                    client.stdin.flush()
                    continue
                elif line.strip() == "CHECK_ROTATED_TLS":
                    check_rotated_tls(client, directory, fingerprint)
                    checked_rotation = True
                elif line.strip() == "CHECK_ADMIN":
                    submit_external()
                elif line.strip() == "CHECK_SECOND_DEVICE":
                    [primary] = request("GET", "devices")
                    [shared] = request("GET", "profiles")
                    challenge = request("POST", "pairing-codes")["code"]
                    secondary = request("POST", "devices/pair", {"code": challenge, "name": "隔离测试机 B"})
                    if primary["id"] == secondary["id"]:
                        raise RuntimeError("两台隔离设备的身份重复")
                    client.stdin.write(secondary["token"] + "\n")
                    client.stdin.flush()
                    continue
                elif line.strip() == "CHECK_GRANT_B":
                    request("PUT", f"profiles/{shared['id']}/devices/{secondary['id']}")
                elif line.strip() == "CHECK_S1_RENAME":
                    same_device_saves = rename_same_device_profiles(request, directory, secondary)
                elif line.strip() == "CHECK_PROTECTED_DELETE":
                    [point] = [v for v in request("GET", "saves") if v["version"] == 6]
                    if not point["protected"] or point["deviceId"] != primary["id"]:
                        raise RuntimeError("交错写入后没有定位到 A 的独立保护点")
                    for _ in range(2):
                        request("DELETE", "saves/" + point["id"], status=409)
                elif line.strip() == "CHECK_REVOKE":
                    request("DELETE", "devices/" + primary["id"])
                else:
                    print(line.rstrip(), flush=True)
                    continue
                client.stdin.write("continue\n")
                client.stdin.flush()
            if client.wait(timeout=30):
                raise RuntimeError("原生协议联调失败")
            if not checked_rotation:
                raise RuntimeError("未执行证书变化检查")
            if check_expiry != checked_expiry:
                raise RuntimeError("未执行自然过期配对检查")
            if same_device_saves is None:
                raise RuntimeError("未执行 S1-01 同名档案验证")
            verify_same_device_archives(directory, same_device_saves, secondary["id"])
        finally:
            if client.poll() is None:
                client.terminate()


def exercise(work, server, build_while_expiring=None):
    directory = work / ("isolated-" + uuid4().hex)
    directory.mkdir()
    for folder in ("local", "progress/slot", "progress/empty", "journal"):
        (directory / folder).mkdir(parents=True)
    (directory / "local/old").write_bytes(b"obsolete")
    (directory / "progress/slot/进度").write_bytes(secrets.token_bytes(128*1024))
    (directory / "progress/empty.bin").touch()
    for name, (_, _, data) in S1_PROGRESS.items():
        slot = directory / name / "slot"
        slot.mkdir(parents=True)
        (slot / "进度.dat").write_bytes(data)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    password = secrets.token_hex(18)
    (directory / "password").write_text(password, encoding="ascii")
    # -verify 仅初始化另一份临时数据并退出，不运行第二个 HTTP 服务。
    subprocess.run([server, "-verify", "-data", "alternate", "-ip", "127.0.0.1",
                    "-password-file", "password"], cwd=directory, timeout=20,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    with subprocess.Popen([server, "-ip", "127.0.0.1", "-listen", f"127.0.0.1:{port}",
                           "-data", "vault", "-password-file", "password"],
                          cwd=directory, stderr=subprocess.DEVNULL) as proc:
        try:
            for _ in range(120):
                if proc.poll() is not None:
                    raise RuntimeError("Go 服务未启动")
                if (directory / "vault/server.crt").exists():
                    (directory / "password").unlink(missing_ok=True)
                    try:
                        coordinate(port, directory, password, work / "protocol.exe", build_while_expiring)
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
    parser.add_argument("--check-expiry", action="store_true", help="额外验证 C1-02，等待隔离配对码自然过期约 5 分钟")
    args = parser.parse_args()
    cache = args.cache.resolve()
    work = cache / ("tls-" + uuid4().hex)
    work.mkdir(parents=True)
    try:
        def compile_client():
            build(cache, work, args.offline)

        if args.check_expiry:
            exercise(work, args.server.resolve(), compile_client)
        else:
            compile_client()
            exercise(work, args.server.resolve())
    finally:
        if work.resolve().parent != cache:
            raise RuntimeError("临时测试路径发生变化，已停止清理")
        shutil.rmtree(work)


if __name__ == "__main__":
    main()

