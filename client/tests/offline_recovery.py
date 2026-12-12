"""S3-04 的离线部分。Windows x64，使用已有 MSVC 和 run.py 的测试依赖缓存。

在项目根目录执行 python -B -X utf8 client/tests/offline_recovery.py --cache dist/test-sdk
默认全程不联网。缓存必须已包含完整的 zlib.zip 和 nlohmann/json.hpp。
可附加 --server dist/test/switch-vault.exe，缓存中还需有 protocol.py 使用的 mbed.zip。

三个独立合成目录分别在写入前、移除部分旧文件后、完整写入但尚未复核时强制终止
测试子进程。部分移除场景还会破坏较新任务槽的一字节摘要，核实冗余记录能用于恢复。
移走导入源后，新进程只能依靠本机目录、双槽记录和本地恢复 ZIP。
前三例保护点回执为测试替身。指定 --server 时额外执行第四例，启动全新 127.0.0.1
测试实例。保护副本入库并发生部分写入后，终止客户端与服务端。新进程没有服务端口
或访问凭据，只能离线恢复。重新启动同一目录的服务，再次查询原保护版本并补报任务。
仅验证 Windows 进程中断，不涵盖实际断电、Switch 文件系统提交，不修改系统网络配置。
"""
import sys

sys.dont_write_bytecode = True

import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import time
from uuid import uuid4
from zipfile import ZipFile

from run import CLIENT, ROOT, ZLIB_SHA, ZLIB_URL, get, msvc_environment


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def build(cache, work, https=False):
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    get(cache / "nlohmann/json.hpp", *lock["json.hpp"], offline=True)
    get(cache / "zlib.zip", ZLIB_URL, ZLIB_SHA, offline=True)
    with ZipFile(cache / "zlib.zip") as archive:
        archive.extractall(work)
    env = msvc_environment()
    env["TMP"] = env["TEMP"] = str(work)
    cl = shutil.which("cl.exe", path=env["PATH"])
    zlib = work / "zlib-1.3.1"
    mini = zlib / "contrib/minizip"
    c = [*zlib.glob("*.c"), *(mini / f"{name}.c" for name in ("ioapi", "unzip", "zip"))]
    cpp = [CLIENT / "source" / f"{name}.cpp" for name in ("common", "archive", "engine")]
    flags = ["/nologo", "/utf-8", "/MP4", "/Od", "/D_CRT_SECURE_NO_WARNINGS",
             "/D_CRT_NONSTDC_NO_DEPRECATE", f"/I{zlib}", f"/I{mini.parent}"]
    libraries = ["bcrypt.lib"]
    if https:
        from reconnect_fixture import with_https
        with_https(cache, work, c, cpp, flags, libraries)
    subprocess.run([cl, *flags, "/c", *c], cwd=work, env=env, check=True)
    subprocess.run([cl, *flags, "/EHsc", "/std:c++17", f"/I{cache}", f"/I{CLIENT / 'include'}",
                    *cpp, CLIENT / "tests/offline_recovery.cpp", *work.glob("*.obj"),
                    *libraries, "/Fe:recovery.exe"], cwd=work, env=env, check=True)
    return work / "recovery.exe"


def tree(root):
    # Python 独立逐字节比较，保留空文件和空目录的区别。
    return {item.relative_to(root).as_posix(): None if item.is_dir() else item.read_bytes()
            for item in root.rglob("*")}


def wire(info):
    return (json.dumps(info) + "\n").encode("ascii")


def interrupt(args, case, stage, session=None):
    ready = case / "ready.json"
    with subprocess.Popen([*args, "interrupt"], cwd=case,
                          stdin=subprocess.PIPE if session else subprocess.DEVNULL) as child:
        try:
            if session:
                child.stdin.write(wire(session))
                child.stdin.close()
            until = time.monotonic() + 20
            while not ready.is_file():
                check(child.poll() is None, f"{stage} 未到达中断点即退出")
                check(time.monotonic() < until, f"{stage} 等待中断点超时")
                time.sleep(0.02)
            info = json.loads(ready.read_text("utf-8"))
            check(info["pid"] == child.pid and info["stage"] == stage and child.poll() is None,
                  "就绪标记与本次测试子进程不符")
            child.kill()
            check(child.wait(timeout=10) != 0, "导入进程正常退出，未执行强制中断")
            return info
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=10)


def damage_newest_pending(state, op):
    slots = []
    for suffix in (0, 1):
        path = state / f"pending.{suffix}"
        data = path.read_bytes()
        check(sha256(data[64:]).hexdigest().encode("ascii") == data[:64], "中断后存在无效的任务槽")
        envelope = json.loads(data[64:])
        seq, value = envelope["seq"], envelope["value"]
        check(seq % 2 == suffix and value["op"] == op, "冗余记录与当前恢复任务不符")
        slots.append((seq, path, value))
    (older, _, prior), (newer, path, current) = sorted(slots)
    check(newer == older + 1 and current == prior, "两份任务记录不是同一任务的连续写入")
    with path.open("r+b") as slot:
        first = slot.read(1)
        slot.seek(0)
        slot.write(b"1" if first == b"0" else b"0")
    print(f"OK S3-04 两槽均已校验，强制中断后单独破坏较新任务槽 {path.name} 的摘要", flush=True)


def scenario(exe, stage, service=None):
    token = uuid4().hex
    case = exe.parent / f"case-{token}"
    case.mkdir()
    (case / "scope").write_text(token, encoding="ascii")
    save, source, state = case / "save", case / "source", case / "state"
    (save / "slot").mkdir(parents=True)
    (save / "empty").mkdir()
    (save / "slot/progress.bin").write_bytes(bytes(range(256)) * 300)
    (save / "空文件").write_bytes(b"")
    (save / "z-last").write_bytes(b"original")
    (source / "slot").mkdir(parents=True)
    (source / "slot/next.bin").write_bytes(b"other version")
    before, after = tree(save), tree(source)
    args = [exe, token, stage]
    online = offline = None
    if service:
        args.append("loopback")
        service.start()
        online = service.provision()

    def restart(mode):
        data = online if mode == "reconnect" else offline
        io = {"input": wire(data)} if data else {"stdin": subprocess.DEVNULL}
        subprocess.run([*args, mode], cwd=case, check=True, timeout=20, **io)

    info = interrupt(args, case, stage, online)
    if service:
        service.stop()
        online.update(info)
        offline = {k: v for k, v in online.items() if k not in {"port", "token"}}
        print("OK S3-04 临时服务已退出，后续离线进程不接收端口或令牌", flush=True)
    # 与下一进程的工作目录分离，禁止借助导入源完成复核。
    (case / "incoming.zip").rename(exe.parent / f"{token}.incoming.zip")
    source.rename(exe.parent / f"{token}.source")
    observed = tree(save)
    if stage == "partial":
        check("z-last" not in observed and "slot/progress.bin" in observed and
              observed != before and observed != after, "旧文件尚未部分移除")
    else:
        check(observed == (before if stage == "before" else after), "中断时的目录内容错误")
    backups = list(state.glob("*.original.zip"))
    check(len(backups) == 1 and backups[0].name == info["op"] + ".original.zip", "缺失本地恢复副本")
    backup = backups[0]
    original = backup.read_bytes()
    check(sha256(original).hexdigest() == info["zipHash"], "本地恢复点与中断日志摘要不同")
    with ZipFile(backup) as archive:
        archived = {i.filename[5:].rstrip("/"): None if i.is_dir() else archive.read(i)
                    for i in archive.infolist() if i.filename.startswith("save/")}
        check(archived == before, "ZIP 中的恢复副本与原始合成进度不同")
    if stage == "partial":
        damage_newest_pending(state, info["op"])
        untouched = tree(state)
        restart("guard")
        check(tree(save) == observed and tree(state) == untouched, "缺少确认时发生写入")
        backup.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
        damaged = tree(state)
        restart("corrupt")
        check(tree(save) == observed and tree(state) == damaged, "副本损坏时发生写入")
        backup.write_bytes(original)
    restart("resolve")
    check(tree(save) == (after if stage == "after" else before), "离线恢复后逐文件字节或目录不同")
    check(sha256(backup.read_bytes()).digest() == sha256(original).digest(), "恢复副本已被改变")
    settled = tree(case)
    restart("recheck")
    check(tree(case) == settled, "再次启动时重写了已处理的现场")
    if service:
        service.start()
        check(not service.request("GET", "tasks"), "补报前已存在任务结果")
        restart("reconnect")
        [task] = service.request("GET", "tasks")
        check(task["id"] == info["op"] and task["deviceId"] == online["device"] and
              task["kind"] == "restore" and task["status"] == "failed" and task["message"] == "已核实原进度",
              "服务端未收到本次导入失败并恢复原进度的任务结果")
        audit = service.request("GET", f"logs?q={info['op']}&limit=100")["items"]
        action = f"PUT device-tasks/{info['op']} restore failed"
        check(sum(item["action"] == action and item["actor"] == online["device"] and
                  item["status"] == 200 for item in audit) == 1, "任务号没有定位到唯一的离线恢复结果")
        logs = json.dumps(service.request("GET", "logs"), ensure_ascii=False)
        import re
        check(all(s and s not in logs for s in (service.password, service.cookie.partition("=")[2],
                                                online["token"])) and
              not re.search(r"(?<![a-zA-Z0-9])" + service.code + r"(?![a-zA-Z0-9])", logs),
              "敏感值进入审计日志")
        print("OK OPS-03 恢复失败补报按任务号唯一命中，未记录密码、配对码、会话或设备凭据", flush=True)
        [point] = [s for s in service.request("GET", "saves") if s["protected"]]
        check(point["id"] == info["point"] and point["version"] == 2 and
              point["archiveSha256"] == info["zipHash"] and (case / "confirmed.zip").read_bytes() == original,
              "管理端、下载的保护点和本地副本不一致")
        check(tree(save) == before, "重新连接改动了离线恢复的进度")
        print("OK S3-04 管理端核实补报结果，远端保护副本与本地 ZIP 逐字节相同", flush=True)
    print(f"OK S3-04 {stage}  已中断进程 {info['pid']}，新进程离线处理并再次启动核对", flush=True)


def run(cache, server=None):
    check(sys.platform == "win32" and cache.is_dir(), "需要本机 Windows 与现有测试缓存目录")
    name = "s3-04-" + uuid4().hex
    work = cache / name
    work.mkdir()
    try:
        exe = build(cache, work, server is not None)
        for stage in ("before", "partial", "after"):
            scenario(exe, stage)
        if server:
            from reconnect_fixture import LoopbackVault
            service = LoopbackVault(work, server)
            try:
                scenario(exe, "partial", service)
            finally:
                service.stop()
            print("PASS S3-04 四次 Windows 进程中断，含真实回环服务停启、离线恢复与重连补报。未验证实际断电。")
        else:
            print("PASS S3-04 离线部分，三次真实 Windows 进程中断。未验证断电和服务器重连。")
    finally:
        check(work.resolve() == cache / name, "临时目录路径变化，拒绝清理")
        shutil.rmtree(work)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--server", type=Path, help="可选的 Go 服务程序，仅用于启动全新的临时回环实例")
    parser.add_argument("--offline", action="store_true", help="兼容其他测试脚本，无论是否指定都仅使用缓存")
    args = parser.parse_args()
    run(args.cache.resolve(), args.server.resolve(strict=True) if args.server else None)
