"""Refresh the server notices from the exact, already-downloaded Go modules."""
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def go(*args):
    env = dict(os.environ, GOOS="linux", GOARCH="amd64", CGO_ENABLED="0", GOPROXY="off")
    return subprocess.check_output(["go", *args], cwd=ROOT, env=env, encoding="utf8").strip()


def notices():
    data = json.loads(go("env", "-json", "GOROOT", "GOVERSION", "GOMODCACHE"))
    packages = set(go("list", "-deps", "./server").splitlines())
    modules = json.loads(go("mod", "edit", "-json"))["Require"]
    goroot = Path(data["GOROOT"])
    yield "Go runtime and standard library " + data["GOVERSION"], goroot, ["LICENSE", "PATENTS"]
    for vendor in sorted((goroot / "src/vendor/golang.org/x").iterdir()):
        if any(p.startswith("vendor/golang.org/x/" + vendor.name + "/") for p in packages):
            yield "Go stdlib vendor golang.org/x/" + vendor.name, vendor, ["LICENSE", "PATENTS"]
    for entry in sorted(modules, key=lambda m: m["Path"]):
        path, version = entry["Path"], entry["Version"]
        mod = Path(data["GOMODCACHE"]) / (path + "@" + version)
        if not (mod / "LICENSE").is_file():
            raise SystemExit("请先下载固定依赖 " + path + "@" + version)
        linked = sorted(p for p in packages if p == path or p.startswith(path + "/"))
        label = path + " " + version + "\n" + (", ".join(linked) if linked else "模块图中的间接依赖，当前 Linux amd64 未直接编入")
        files = [f.name for f in sorted(mod.iterdir()) if f.name.startswith(("LICENSE", "PATENTS")) and f.is_file()]
        for pkg in linked:
            if pkg != path:
                sub = mod / pkg[len(path) + 1:]
                files += [p.relative_to(mod).as_posix() for p in sorted(sub.glob("LICENSE*")) if p.is_file()]
        yield label, mod, files
    yield "Web · @noble/hashes", ROOT / "web", ["noble-hashes-LICENSE.txt"]


if __name__ == "__main__":
    contents = [
        "Switch Vault · Linux 服务端与内嵌网页第三方声明",
        "目标平台 Linux amd64，CGO_ENABLED=0。",
        "下文保留上游提供的完整许可声明。部分声明还涵盖上游自身的测试、工具及其他平台。",
        "更新 Go 版本或依赖后，在项目根目录执行 python scripts/server-notices.py 重新生成。",
        "",
    ]
    for component, folder, files in notices():
        contents.extend(["=" * 76, component, "=" * 76])
        for filename in files:
            text = (folder / filename).read_text(encoding="utf-8")
            contents.extend(["--- " + filename + " ---", text.rstrip(), ""])
    destination = ROOT / "server/THIRD_PARTY_NOTICES.txt"
    destination.write_text("\n".join(contents), encoding="utf-8", newline="\n")
    print(destination, destination.stat().st_size)
