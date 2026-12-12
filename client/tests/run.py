"""Compile and run Windows-only isolation tests against the client's native C++ code."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
from uuid import uuid4
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[2]
CLIENT = ROOT / "client"
ZLIB_URL = "https://codeload.github.com/madler/zlib/zip/refs/tags/v1.3.1"
ZLIB_SHA = "50b24b47bf19e1f35d2a21ff36d2a366638cdf958219a66f30ce0861201760e6"


def get(package, url, sha, offline):
    if not package.exists() and not offline:
        package.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["curl.exe", "-fsSL", "--proto", "=https", "--retry", "3",
                        "-o", package, url], check=True)
    if not package.is_file() or hashlib.sha256(package.read_bytes()).hexdigest() != sha:
        raise SystemExit(f"请检查测试依赖是否存在并符合版本要求 {package}")


def msvc_environment():
    if shutil.which("cl") and "INCLUDE" in os.environ:
        return os.environ.copy()
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    vs = subprocess.check_output([vswhere, "-latest", "-products", "*", "-requires",
                                  "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                  "-property", "installationPath", "-utf8"]).decode("utf-8").strip()
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    if not vcvars.is_file():
        raise SystemExit("请在已安装 Visual Studio C++ 桌面开发工具的 Windows x64 电脑上运行")
    env = dict(os.environ, SV_VCVARS=str(vcvars))
    output = subprocess.check_output('cmd.exe /u /d /c call "%SV_VCVARS%" >nul && set',
                                     env=env).decode("utf-16-le")
    return {k.upper(): v for line in output.splitlines() for k, sep, v in [line.partition("=")] if sep and k}


def run(cache, offline):
    env = msvc_environment()
    cache.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(cache).free < 5 << 30:
        raise SystemExit("分段测试需要至少 5 GiB 可用空间")
    archive = cache / "zlib.zip"
    header = cache / "nlohmann/json.hpp"
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    get(archive, ZLIB_URL, ZLIB_SHA, offline)
    get(header, *lock["json.hpp"], offline)
    # Test paths are relative to a new private directory. Never run from an
    # existing save folder and never accept arbitrary destinations.
    scratch = cache / ("isolated-" + uuid4().hex)
    scratch.mkdir()
    try:
        with ZipFile(archive) as z:
            z.extractall(scratch)
        zlib = scratch / "zlib-1.3.1"
        contrib = zlib / "contrib"
        c = list(zlib.glob("*.c")) + [contrib / "minizip" / (n + ".c") for n in ("ioapi","zip","unzip")]
        cpp = [CLIENT / "source" / (n + ".cpp") for n in ("common","archive","engine")]
        cpp.append(CLIENT / "tests/safety.cpp")
        flags = ["/nologo", "/utf-8", "/O2", "/D_CRT_SECURE_NO_WARNINGS",
                 "/D_CRT_NONSTDC_NO_DEPRECATE", "/I" + str(zlib), "/I" + str(contrib)]
        env["TMP"] = env["TEMP"] = str(scratch)
        cl = shutil.which("cl.exe", path=env["PATH"])
        subprocess.run([cl, *flags, "/c", *c], cwd=scratch, env=env, check=True)
        subprocess.run([cl, *flags, "/EHsc", "/std:c++17", "/I" + str(cache),
                        "/I" + str(CLIENT / "include"), *cpp, *scratch.glob("*.obj"),
                        "bcrypt.lib", "/Fe:safety.exe"], cwd=scratch, env=env, check=True)
        isolated = scratch / "data"
        isolated.mkdir()
        shutil.copyfile(ROOT / "docs/fixtures/save-v1-test.zip", isolated / "fixture.zip")
        subprocess.run([scratch / "safety.exe"], cwd=isolated, env=env, check=True)
    finally:
        if scratch.resolve().parent != cache:
            raise RuntimeError("临时测试路径发生变化，已停止清理")
        shutil.rmtree(scratch)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    run(args.cache.resolve(), args.offline)
