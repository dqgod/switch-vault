"""Run the production C++ inspection branches against isolated libnx fixtures on Windows."""
from pathlib import Path
import shutil
import subprocess
from uuid import uuid4
from run import CLIENT, msvc_environment

env = msvc_environment()
tests = Path(__file__).resolve().parent
cl = shutil.which("cl.exe", path=env["PATH"])
cache = (CLIENT.parent / "dist").resolve()
tmp = cache / ("sv-check-" + uuid4().hex)
tmp.mkdir(parents=True)
try:
    env["TEMP"] = env["TMP"] = str(tmp)
    subprocess.run([cl, "/nologo", "/std:c++17", "/EHsc", "/W4", "/utf-8",
                    "/DSV_INSTALL_TEST", "/D__SWITCH__", "/I" + str(tests / "install_fixture"),
                    "/I" + str(CLIENT / "include"), CLIENT / "source/install_check.cpp",
                    tests / "install_check_test.cpp", "/Fe:check.exe"], cwd=tmp, env=env, check=True)
    subprocess.run([Path(tmp) / "check.exe"], cwd=tmp, env=env, check=True)
finally:
    if tmp.resolve().parent != cache:
        raise RuntimeError("测试目录位置改变，已停止清理")
    shutil.rmtree(tmp)
