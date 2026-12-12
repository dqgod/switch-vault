"""Windows 离线界面回归。只从现有缓存读取已锁定的 JSON 头文件。"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from uuid import uuid4

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE.parent))
from run import CLIENT, ROOT, msvc_environment


def read_header(cache):
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
    expected = lock["json.hpp"][1]
    caches = [cache] if cache else [ROOT / "dist/cache/nsdk", ROOT / "dist/cache/sdk", ROOT / "dist/test-sdk", ROOT / "dist/sdk"]
    for directory in caches:
        for name in ("nlohmann/json.hpp", "json.hpp", "opt/devkitpro/portlibs/switch/include/nlohmann/json.hpp"):
            path = directory / name
            if path.is_file():
                data = path.read_bytes()
                if hashlib.sha256(data).hexdigest() != expected:
                    raise SystemExit(f"JSON 头文件与 scripts/sdk.lock.json 不符，已停止。请检查 {path}")
                return data
    raise SystemExit("未找到 JSON 头文件。请用 --cache 指向 scripts/sdk.py 或 client/tests/run.py 已准备的缓存。")


def test_unit():
    # 原样取出需要的函数，其他包含设备操作的代码不参与链接。
    ranges = {
        "device.cpp": [("string idOf(u64 id)", "string userKey(AccountUid uid)"),
                       ("void exclusive()", "\n}\n}\nvoid check(Result rc"),
                       ("Target Game::target(", "Device::Device()")],
        "app.cpp": [("User App::user()", "void App::persist()"),
                    ("void App::search()", "void App::loadSaves()"),
                    ("bool App::matchesDownload", "void App::nextVersion")],
        "main.cpp": [("void App::keepAwake", "bool App::keyboard"),
                     ("bool App::touched", "void App::activate"),
                     ("void App::input", "void App::loop")],
        "transfer.cpp": [("Count Transfer::total", "void Transfer::load")],
    }
    # 先加载正式头文件，之后仅替换此次编译单元的时间读取。
    unit = ['#include "app.hpp"', '#define nowMs() testFrameTime',
            '#include "view.cpp"', 'namespace sv {']
    for name, markers in ranges.items():
        text = (CLIENT / "source" / name).read_text(encoding="utf-8")
        for start, end in markers:
            if text.count(start) != 1 or text.count(end) != 1 or text.index(start) >= text.index(end):
                raise SystemExit(f"{name} 定义已改变，请检查离线夹具取用范围 {start} 至 {end}")
            i = text.index(start)
            unit.append(f'#line {text[:i].count(chr(10))+1} "{name}"')
            unit.append(text[i:text.index(end)])
            if start=="void exclusive()":
                unit.append("}")
    return "\n".join([*unit, "}", "#undef nowMs", ""])


def run_frames(cache, output):
    header = read_header(cache)
    code = test_unit()
    env = msvc_environment()
    compiler = shutil.which("cl.exe", path=env["PATH"])
    if not compiler:
        raise SystemExit("未找到 MSVC 编译器，请检查 Windows x64 的 C++ 桌面开发工具。")
    base = output.resolve()
    temp = base / ("frames-" + uuid4().hex)
    temp.mkdir(parents=True)
    try:
        (temp / "nlohmann").mkdir()
        (temp / "nlohmann/json.hpp").write_bytes(header)
        (temp / "methods.cpp").write_text(code, encoding="utf-8")
        env["TMP"] = env["TEMP"] = str(temp)
        include = ["/I" + str(p) for p in (HERE / "stubs", temp, CLIENT / "include", CLIENT / "source")]
        subprocess.run([compiler, "/nologo", "/utf-8", "/O2", "/EHsc", "/std:c++17", "/MP4",
                        "/D_CRT_SECURE_NO_WARNINGS", *include, "methods.cpp", HERE / "checks.cpp",
                        CLIENT / "source/common.cpp", CLIENT / "source/display.cpp", "bcrypt.lib",
                        "/Fe:frames.exe"], cwd=temp, env=env, check=True)
        subprocess.run([temp / "frames.exe"], cwd=temp, env=env, check=True, timeout=120)
    finally:
        if temp.resolve().parent != base:
            raise RuntimeError("临时目录位置已改变，已停止清理")
        shutil.rmtree(temp)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, help="指定已有缓存目录，默认依次查找 dist/cache 中的 nsdk 或 sdk、dist/test-sdk、dist/sdk")
    parser.add_argument("--work", type=Path, default=ROOT / "dist", help="临时编译目录的上级目录")
    args = parser.parse_args()
    run_frames(args.cache, args.work)
