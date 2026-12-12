"""S3-04 的离线部分。Windows x64，使用已有 MSVC 和 run.py 的测试依赖缓存。

在项目根目录执行 python -B -X utf8 client/tests/offline_recovery.py --cache dist/test-sdk
全程不联网。缓存必须已包含完整的 zlib.zip 和 nlohmann/json.hpp。

三个独立合成目录分别在写入前、移除部分旧文件后、完整写入但尚未复核时强制终止
测试子进程。部分移除场景还会破坏较新任务槽的一字节摘要，核实冗余记录能用于恢复。
移走导入源后，新进程只能依靠本机目录、双槽记录和本地恢复 ZIP。
保护点回执为测试替身。这里验证 Windows 进程中断，不涵盖实际断电、Switch
文件系统提交、重连后服务器查询保护点，也不会操作主机、真实存档或系统网络配置。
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


def build(cache, work):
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
    subprocess.run([cl, *flags, "/c", *c], cwd=work, env=env, check=True)
    subprocess.run([cl, *flags, "/EHsc", "/std:c++17", f"/I{cache}", f"/I{CLIENT / 'include'}",
                    *cpp, CLIENT / "tests/offline_recovery.cpp", *work.glob("*.obj"),
                    "bcrypt.lib", "/Fe:recovery.exe"], cwd=work, env=env, check=True)
    return work / "recovery.exe"


def tree(root):
    # Python 独立逐字节比较，保留空文件和空目录的区别。
    return {item.relative_to(root).as_posix(): None if item.is_dir() else item.read_bytes()
            for item in root.rglob("*")}


def interrupt(args, case, stage):
    ready = case / "ready.json"
    with subprocess.Popen([*args, "interrupt"], cwd=case, stdin=subprocess.DEVNULL) as child:
        try:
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


def scenario(exe, stage):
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

    def restart(mode):
        subprocess.run([*args, mode], cwd=case, stdin=subprocess.DEVNULL, check=True, timeout=20)

    info = interrupt(args, case, stage)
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
    print(f"OK S3-04 {stage}  已中断进程 {info['pid']}，新进程离线处理并再次启动核对", flush=True)


def run(cache):
    check(sys.platform == "win32" and cache.is_dir(), "需要本机 Windows 与现有测试缓存目录")
    name = "s3-04-" + uuid4().hex
    work = cache / name
    work.mkdir()
    try:
        exe = build(cache, work)
        for stage in ("before", "partial", "after"):
            scenario(exe, stage)
        print("PASS S3-04 离线部分，三次真实 Windows 进程中断。未验证断电和服务器重连。")
    finally:
        check(work.resolve() == cache / name, "临时目录路径变化，拒绝清理")
        shutil.rmtree(work)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--offline", action="store_true", help="兼容其他测试脚本，无论是否指定都仅使用缓存")
    run(parser.parse_args().cache.resolve())
