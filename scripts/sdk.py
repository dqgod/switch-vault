"""Build Switch Vault on Windows x64 using pinned upstream packages (Python 3.14+)."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
from contextlib import contextmanager
from uuid import uuid4


ROOT = Path(__file__).resolve().parents[1]
LOCK = Path(__file__).with_suffix(".lock.json")
PROGRAM = "switch-vault"
ARCH = ["-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]


def sha256(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def download(cache, name, url, expected, offline):
    target = cache / name
    if target.exists() and sha256(target) == expected:
        return
    if offline:
        raise SystemExit(f"离线包缺失或摘要不符，请重新获取 {name}")
    part = target.with_suffix(target.suffix + ".part")
    print(f"获取 {name}", flush=True)
    subprocess.run(["curl.exe", "-fsSL", "--proto", "=https", "--retry", "3",
                    "--max-time", "600", "-o", part, url], check=True)
    if sha256(part) != expected:
        raise SystemExit(f"包摘要不符，停止解包 {name}")
    part.replace(target)


def prepare(cache, offline):
    cache.mkdir(exist_ok=True, parents=True)
    sdk = cache / "opt/devkitpro"
    marker = cache / "installed.sha256"
    fingerprint = sha256(LOCK)
    if marker.exists() and marker.read_text() == fingerprint and sdk.is_dir():
        return sdk
    packages = json.loads(LOCK.read_text(encoding="utf-8"))
    with ThreadPoolExecutor(max_workers=4) as pool:
        jobs = [pool.submit(download, cache, name, url, h, offline)
                for name, (url, h) in packages.items()]
        for job in jobs:
            job.result()

    # Only expand compiler/library payloads. Do not run package hooks or set
    # persistent environment variables. Resolve tar hardlinks by making copies.
    for name in packages:
        if name == "json.hpp":
            continue
        print("展开", name, flush=True)
        with tarfile.open(cache / name) as archive:
            for entry in archive:
                if not entry.name.startswith("opt/devkitpro/"):
                    continue
                if entry.isfile():
                    archive.extract(entry, cache, filter="data")
                elif entry.islnk():
                    src = (cache / entry.linkname).resolve()
                    dst = (cache / entry.name).resolve()
                    if not (src.is_relative_to(sdk) and dst.is_relative_to(sdk)):
                        raise ValueError("拒绝包中的越界路径")
                    dst.parent.mkdir(exist_ok=True, parents=True)
                    shutil.copyfile(src, dst)
    include = sdk / "portlibs/switch/include/nlohmann"
    include.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(cache / "json.hpp", include / "json.hpp")
    marker.write_text(fingerprint)
    return sdk


def verify_nro(path):
    blob = path.read_bytes()
    if blob[0x10:0x14] != b"NRO0":
        raise ValueError("未找到 NRO 头")
    end = struct.unpack_from("<I", blob, 0x18)[0]
    if not (0x80 <= end < len(blob)) or blob[end:end + 4] != b"ASET":
        raise ValueError("NRO 缺少资源表")
    for i in range(3):
        pos, size = struct.unpack_from("<II", blob, 0x20 + i * 8)
        if not size or pos + size > end or pos % 4096:
            raise ValueError(f"NRO 段无效 {i}")
    icon, length, info, size = struct.unpack_from("<QQQQ", blob, end + 8)
    if (size != 0x4000 or end + info + size > len(blob) or
            blob[end + icon:end + icon + 2] != bytes.fromhex("ffd8") or
            end + icon + length > len(blob)):
        raise ValueError("图标或 NACP 无效")


@contextmanager
def build_dir(out):
    # Windows sandboxed compilers need to inherit the parent directory ACL.
    directory = out / ("build-" + uuid4().hex)
    directory.mkdir()
    try:
        yield directory
    finally:
        if directory.resolve().parent != out:
            raise RuntimeError("构建路径已变化，已停止清理")
        shutil.rmtree(directory)


def build(sdk, client, out, version, jobs):
    port = sdk / "portlibs/switch"
    nx = sdk / "libnx"
    bin_dir = sdk / "tools/bin"
    cxx = sdk / "devkitA64/bin/aarch64-none-elf-g++.exe"
    sources = sorted((client / "source").rglob("*.cpp"))
    if not sources:
        raise SystemExit(f"未找到 C++ 源码 {client / 'source'}")
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, DEVKITPRO=sdk.as_posix(), SOURCE_DATE_EPOCH="0")
    # The linker script derives the module name from the ELF basename.
    with build_dir(out) as tmp:
        def run(*cmd):
            subprocess.run(cmd, env=env, cwd=tmp, check=True)

        def compile_unit(pair):
            i, src = pair
            name = f"unit{i}.o"
            print("编译", src.name, flush=True)
            includes = [nx / "include", port / "include",
                        port / "include/freetype2"]
            run(cxx, *ARCH, "-std=gnu++17", "-fexceptions", "-D__SWITCH__",
                "-ffunction-sections", "-fdata-sections", "-Wall", "-Wextra",
                "-Werror=return-type", "-O2", "-finput-charset=UTF-8",
                f"-ffile-prefix-map={client.as_posix()}=client",
                f"-ffile-prefix-map={sdk.as_posix()}=/opt/devkitpro",
                "-I" + (client / "include").as_posix(),
                *["-isystem" + p.as_posix() for p in includes],
                "-c", src.as_posix(), "-o", name)
            return name

        run(cxx, "--version")
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            objects = list(pool.map(compile_unit, enumerate(sources)))
        libs = ["freetype", "harfbuzz", "png", "bz2", "minizip", "z", "turbojpeg", "jpeg",
                "mbedtls", "mbedx509", "mbedcrypto", "nx"]
        elf, nacp, nro = [PROGRAM + ext for ext in (".elf", ".nacp", ".nro")]
        run(cxx, *ARCH, f"-specs={nx.as_posix()}/switch.specs", *objects,
            f"-L{nx.as_posix()}/lib", f"-L{port.as_posix()}/lib", "-Wl,--start-group",
            *["-l" + name for name in libs], "-Wl,--end-group", "-o", elf)
        run(bin_dir / "nacptool.exe", "--create", "Switch Vault", "Switch Vault", version, nacp)
        icon = client / "icon.jpg"
        if not icon.exists():
            icon = nx / "default_icon.jpg"
        run(bin_dir / "elf2nro.exe", elf, nro, "--icon=" + icon.as_posix(), "--nacp=" + nacp)
        verify_nro(Path(tmp) / nro)
        notices = ROOT / "client/THIRD_PARTY_NOTICES.txt"
        if notices.resolve() != out / notices.name:
            shutil.copyfile(notices, out / notices.name)
        (Path(tmp) / nro).replace(out / nro)
        print(out / nro, sha256(out / nro))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "dist/sdk")
    parser.add_argument("--client", type=Path, default=ROOT / "client")
    parser.add_argument("--out", type=Path, default=ROOT / "dist/switch/switch-vault")
    parser.add_argument("--version", default="0.2.6")
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    if sys.version_info < (3, 14) or os.name != "nt":
        parser.error("锁定的工具链需要 Windows x64 和 Python 3.14+")
    prepared = prepare(args.cache.resolve(), args.offline)
    if not args.prepare_only:
        build(prepared, args.client.resolve(), args.out.resolve(), args.version, args.jobs)
