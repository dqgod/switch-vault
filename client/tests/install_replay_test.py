"""Build only the journal predicates, with libnx and NCM entirely excluded."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
from uuid import uuid4
from run import CLIENT, ROOT, get, msvc_environment

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--cache", type=Path, default=ROOT / "dist/test-sdk")
parser.add_argument("--offline", action="store_true")
args = parser.parse_args()
cache = args.cache.resolve()
lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf-8"))
get(cache / "nlohmann/json.hpp", *lock["json.hpp"], args.offline)
env = msvc_environment()
cl = shutil.which("cl.exe", path=env["PATH"])
scratch = cache / ("receipt-" + uuid4().hex)
scratch.mkdir(parents=True)
try:
    env["TEMP"] = env["TMP"] = str(scratch)
    subprocess.run([cl, "/nologo", "/std:c++17", "/EHsc", "/utf-8", "/MP2",
                    "/D_CRT_SECURE_NO_WARNINGS", "/I" + str(cache), "/I" + str(CLIENT / "include"),
                    CLIENT / "source/common.cpp", CLIENT / "tests/install_replay_test.cpp",
                    "bcrypt.lib", "/Fe:receipts.exe"], cwd=scratch, env=env, check=True)
    subprocess.run([scratch / "receipts.exe"], cwd=scratch, env=env, check=True)
finally:
    if scratch.resolve().parent != cache:
        raise RuntimeError("测试目录位置改变，已停止清理")
    shutil.rmtree(scratch)
