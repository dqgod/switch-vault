"""在 run.sh 新建的极小权限沙箱内验证服务端、HTTPS 和 FAT32 传输。"""
from contextlib import contextmanager
from hashlib import sha256
from http.client import HTTPSConnection
import json
import os
from pathlib import Path
import re
import secrets
import socket
import sqlite3
import ssl
import subprocess
import time

from fixture import blocks, TOTAL

STATE = Path("state")
VOLUME = Path("sdmc:")
HOME = VOLUME / "switch" / "switch-vault"
CHUNK = 4 << 20
EXPECTED = "18c840018042395d4293cf5e8c4a0ed2a513dc5fc0c2cee082509f5d6fc63767"


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


class LocalService:
    def __init__(self):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            self.port = sock.getsockname()[1]
        self.cookie = ""
        self.pin = None

    def request(self, method, path, data=None, headers=None):
        conn = HTTPSConnection("127.0.0.1", self.port, timeout=1500 if path.endswith("/complete") else 60,
                               context=self.tls)
        options = {"Origin": f"https://127.0.0.1:{self.port}", "Cookie": self.cookie}
        if isinstance(data, dict):
            data = json.dumps(data).encode()
            options["Content-Type"] = "application/json"
        if headers:
            options.update(headers)
        try:
            conn.request(method, "/api/v1/" + path, body=data, headers=options)
            response = conn.getresponse()
            if response.getheader("Set-Cookie"):
                self.cookie = response.getheader("Set-Cookie").partition(";")[0]
            result = json.loads(response.read())
            if response.status != 200:
                code = result.get("code", "") if isinstance(result, dict) else ""
                raise RuntimeError(f"{method} {path.split('/')[0]} HTTP {response.status} {code}")
            return result
        finally:
            conn.close()

    @contextmanager
    def running(self):
        password = STATE / "first-password"
        command = ["./server", "-listen", f"127.0.0.1:{self.port}", "-ip", "127.0.0.1", "-data", "state/data"]
        if self.pin is None:
            key = secrets.token_hex(18)
            with password.open("x") as f:
                f.write(key)
            command += ["-password-file", str(password)]
        proc = subprocess.Popen(command)
        try:
            cert = STATE / "data/server.crt"
            for _ in range(200):
                check(proc.poll() is None, "测试服务未启动")
                if cert.is_file():
                    try:
                        self.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                        self.tls.load_verify_locations(cafile=str(cert))
                    except ssl.SSLError:
                        # Go 第一次创建文件时，证书可能还没有写完。
                        time.sleep(0.1)
                        continue
                    try:
                        info = self.request("GET", "health")
                        break
                    except ConnectionRefusedError:
                        pass
                time.sleep(0.1)
            else:
                raise RuntimeError("等待测试服务超时")
            actual = sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).hexdigest()
            check(actual == info["fingerprint"] and info["protocol"] == 1, "证书对应关系或协议错误")
            if self.pin is None:
                self.pin = actual
                password.unlink()
                self.request("POST", "sessions", {"password": key})
            else:
                check(self.pin == actual, "重启后证书改变")
            yield
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=40)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise


def task_stage(service, phase, token, game, offset, required_task=None):
    command = dict(phase=phase, port=service.port, pin=service.pin, token=token, game=game, offset=offset)
    proc = subprocess.run(["./driver"], input=json.dumps(command)+"\n", stdout=subprocess.PIPE,
                          text=True, timeout=1800, check=True)
    result = json.loads(proc.stdout.splitlines()[-1])
    check(result["phase"] == phase and result["verified"] == (phase in ("resume","verify")), "阶段或完成标志错误")
    check(required_task in (None, result["task"]), "重启时任务号改变")
    remote = [t for t in service.request("GET", "tasks") if t["id"] == result["task"]]
    check(len(remote) == 1 and remote[0]["offset"] == result["offset"], "远端任务进度不符")
    status = {"pause":"paused", "denied":"failed", "resume":"done", "verify":"done"}[phase]
    check(remote[0]["status"] == status, "网页任务状态与预期不符")
    if phase == "verify":
        check(result["damageRejected"] and result["scopedCleanup"], "损坏或清理检查未执行")
    print(f"阶段 {phase}，起始 {offset}，末尾 {result['offset']}，服务器记录 {status}")
    return result["offset"],result["task"]


def audit_counts(game):
    db = sqlite3.connect((STATE/"data/vault.db").resolve().as_uri()+"?mode=ro", uri=True)
    try:
        return dict(db.execute("SELECT status, COUNT(*) FROM audit WHERE action=? GROUP BY status",
                               (f"GET games/{game['id']}/content",)))
    finally:
        db.close()


def test():
    check(os.geteuid()==56743 and Path("test-marker").is_file() and os.path.ismount(VOLUME) and
          re.fullmatch(r"/tmp/sv-fat32-[a-zA-Z0-9]{8}",str(Path.cwd())) and not any(STATE.iterdir()),
          "需要 run.sh 创建新的私有目录和空卷")
    started = time.monotonic()
    check(TOTAL == (4<<30)+3, "合成样本长度不匹配")
    source = sha256()
    digest = EXPECTED
    service=LocalService()
    send=service.request
    with service.running():
        challenge=send("POST","pairing-codes")
        token=send("POST","devices/pair",{"name":"隔离 FAT32 测试","code":challenge["code"]})["token"]
        upload=send("POST","uploads",{"name":"inert.nsp","sha256":digest,"size":TOTAL})
        path="uploads/"+upload["id"]
        offset=0
        for block in blocks():
            check(0<len(block)<=CHUNK, "上传块长度不正确")
            source.update(block)
            result=send("PATCH",path,block,{"Upload-Offset":str(offset),"Content-Type":"application/offset+octet-stream"})
            offset+=len(block)
            check(result["offset"]==offset, "上传偏移不一致")
            if offset%(1<<30)==0: print(f"服务端已持久化 {offset} 字节")
        check(offset==TOTAL and source.hexdigest()==digest, "上传长度或合成样本摘要错误")
        print("合成样本上传完毕，等待服务端独立校验")
        game=send("POST",path+"/complete")
        check(game["titleId"]=="010000000000F000" and game["verified"] and game["sha256"]==digest and
              not game["published"],"合成包校验或初始状态异常")
        route="games/"+game["id"]
        game=send("PATCH",route,{"published":True})
        print(f"仅回环服务可见的惰性样本 {TOTAL} 字节，SHA-256 {digest}")
        print("开始在 FAT32 上下载并中途暂停")
        cursor,task=task_stage(service,"pause",token,game,0)
        check((2<<30)+3*CHUNK<=cursor<TOTAL and cursor%CHUNK==0,"首次下载没有暂停在实际断点")
        check(audit_counts(game)=={206:cursor//CHUNK},"首次下载请求数不匹配")
        send("PATCH",route,{"published":False})
    with service.running():
        print("服务已更换进程，沿用临时数据库及设备凭据")
        # 保留旧客户端游戏快照，触发真正的服务器端下架检查。
        rejected,_=task_stage(service,"denied",token,game,cursor,task)
        check(rejected==cursor and audit_counts(game)=={206:cursor//CHUNK,403:1},"下架后仍能取得内容")
        fresh=send("PATCH",route,{"published":True})
        end,_=task_stage(service,"resume",token,fresh,cursor,task)
        check(end==TOTAL, "尾部下载错误")
        parts=[HOME / f"{digest}.{i}.part" for i in range(17)]
        check([p.stat().st_size for p in parts]==[256<<20]*16+[3],"不符合 256 MiB 分段")
        allocated=sum(p.stat().st_blocks*512 for p in parts)
        check(allocated>=TOTAL and len(list(HOME.glob("*.part")))==17,"分段未实际分配或有多余文件")
        check(audit_counts(game)=={206:1026,403:1},"断点续传有额外请求或未执行最终权限复核")
        print(f"17 个实写分段，分配 {allocated} 字节。1,025 次内容分块，1 次最终权限复核，1 次拒绝")
        task_stage(service,"verify",token,fresh,end,task)
        check([p.name for p in HOME.glob("*.part")]==["other.part"],"无关文件未保留")
        check(audit_counts(game)=={206:1026,403:1},"离线摘要复核产生额外下载")
    print(f"PASS G2-01 隔离传输，单字节损坏拒绝及定向清理，耗时 {time.monotonic()-started:.1f} 秒")


if __name__=="__main__":
    test()
