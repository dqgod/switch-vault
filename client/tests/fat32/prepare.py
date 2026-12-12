"""从原生 Windows 测试缓存离线准备 Linux FAT32 测试编译依赖。"""
import argparse
import ast
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
from stat import S_ISLNK
from zipfile import ZipFile

TESTS = Path(__file__).resolve().parents[1]
ROOT = TESTS.parents[1]


def pinned(test, constant):
    # Reuse the exact native-test pins without importing any network downloader
    # or writing __pycache__ into the checkout.
    tree = ast.parse((TESTS / test).read_text(encoding="utf8"))
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(
            isinstance(t, ast.Name) and t.id == constant for t in node.targets
        ):
            return ast.literal_eval(node.value)
    raise SystemExit(f"找不到 {test} 内的固定摘要 {constant}")


def checked(source, expected):
    if not source.is_file() or source.is_symlink() or source.stat().st_size > 32 << 20:
        raise SystemExit(f"缺少本地依赖或文件不正常 {source.name}")
    data = source.read_bytes()
    if sha256(data).hexdigest() != expected:
        raise SystemExit(f"本地依赖 SHA-256 不符 {source.name}")
    return data


def unpack(blob, folder, output):
    with ZipFile(BytesIO(blob)) as archive:
        for entry in archive.infolist():
            if entry.is_dir():
                continue
            pieces = entry.filename.split("/")
            if (pieces[0] != folder or len(pieces) < 2 or any(p in ("", ".", "..") for p in pieces)
                    or ":" in entry.filename or "\\" in entry.filename or S_ISLNK(entry.external_attr >> 16)):
                raise ValueError("拒绝目录越界或符号链接")
            # Keep the build inputs and notices, not upstream test data.
            if len(pieces) > 2 and pieces[1] not in ("include", "library", "3rdparty") and pieces[1:3] != ["contrib", "minizip"]:
                continue
            dest = output.joinpath(*pieces)
            if not dest.resolve().is_relative_to(output):
                raise ValueError("解包路径越界")
            dest.parent.mkdir(parents=True, exist_ok=True)
            with dest.open("xb") as target:
                target.write(archive.read(entry))


def prepare(cache, output):
    if output.exists() or output.is_symlink() or output.is_relative_to(ROOT):
        raise SystemExit("请选择源码目录以外、尚不存在的依赖目录")
    lock = json.loads((ROOT / "scripts/sdk.lock.json").read_text(encoding="utf8"))
    tls = checked(cache / "mbed.zip", pinned("protocol.py", "TLS_SHA"))
    zlib = checked(cache / "zlib.zip", pinned("run.py", "ZLIB_SHA"))
    header = checked(cache / "nlohmann/json.hpp", lock["json.hpp"][1])
    output.mkdir()
    unpack(tls, "mbedtls-2.28.10", output)
    unpack(zlib, "zlib-1.3.1", output)
    (output / "nlohmann").mkdir()
    with (output / "nlohmann/json.hpp").open("xb") as target:
        target.write(header)
    print(f"离线依赖 SHA-256 核验通过，已准备 {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", required=True, type=Path, help="已有的原生测试依赖缓存")
    parser.add_argument("--out", required=True, type=Path, help="源码外的新目录，父目录必须存在")
    args = parser.parse_args()
    if args.out.is_symlink():
        raise SystemExit("依赖输出目录不能是符号链接")
    prepare(args.cache.resolve(strict=True), args.out.resolve())
