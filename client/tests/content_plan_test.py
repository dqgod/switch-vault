"""Exercise the portable content plan and its real segment reader in an isolated directory."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
from uuid import uuid4
from zipfile import ZipFile

from run import CLIENT, ROOT, ZLIB_URL, ZLIB_SHA, get, msvc_environment


def run(cache, offline):
    cache.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(cache).free < (512 << 20):
        raise SystemExit("分段用例需要 512 MiB 可用空间")
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    get(cache / "nlohmann/json.hpp", *lock["json.hpp"], offline)
    get(cache / "zlib.zip", ZLIB_URL, ZLIB_SHA, offline)
    env = msvc_environment()
    cl = shutil.which("cl.exe", path=env["PATH"])
    # Keep test paths short enough for MSVC _wfopen, even with two 64-digit hashes.
    scratch = cache / ("p-" + uuid4().hex[:12])
    scratch.mkdir()
    try:
        env["TMP"] = env["TEMP"] = str(scratch)
        with ZipFile(cache / "zlib.zip") as archive:
            archive.extractall(scratch)
        zlib = scratch / "zlib-1.3.1"
        mini = zlib / "contrib/minizip"
        c = [*zlib.glob("*.c"), *(mini / f"{name}.c" for name in ("ioapi","zip","unzip"))]
        cpp = [CLIENT / "source" / f"{name}.cpp"
               for name in ("common","archive","engine","content_plan","install_transaction")]
        cpp.append(CLIENT / "tests/content_plan_test.cpp")
        flags = ["/nologo", "/utf-8", "/MP4", "/O1", "/D_CRT_SECURE_NO_WARNINGS",
                 "/D_CRT_NONSTDC_NO_DEPRECATE", "/I" + str(zlib), "/I" + str(mini.parent)]
        subprocess.run([cl, *flags, "/c", *c], env=env, cwd=scratch, check=True)
        subprocess.run([cl, *flags, "/EHsc", "/std:c++17", "/I" + str(cache),
                        "/I" + str(CLIENT / "include"), *cpp, *scratch.glob("*.obj"),
                        "bcrypt.lib", "/Fe:plan-tests.exe"], env=env, cwd=scratch, check=True)
        data = scratch / "d"
        data.mkdir()
        subprocess.run([scratch / "plan-tests.exe"], env=env, cwd=data, check=True)
    finally:
        if scratch.resolve().parent != cache:
            raise RuntimeError("测试目录位置改变，已停止清理")
        shutil.rmtree(scratch)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    run(args.cache.resolve(), args.offline)
