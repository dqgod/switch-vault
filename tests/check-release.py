"""只读核对本次构建、源码及最终版发行包。不会连接服务器或外部设备。"""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import tarfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SD = "switch-vault-sd.zip"
LINUX = "switch-vault-linux-amd64.tar.gz"
SOURCE = "switch-vault-source.zip"
SUMMARY = "SHA256SUMS.txt"
NRO = "switch/switch-vault/switch-vault.nro"
CLIENT_NOTICE = "switch/switch-vault/THIRD_PARTY_NOTICES.txt"
ELF = "linux-amd64/switch-vault"
# Verified pairs only. The NRO can receive a client-only patch without
# changing the Linux service or treating every future version as compatible.
SERVER_FOR_CLIENT = {
    "0.2.0": "0.2.0-dev",
    "0.2.1": "0.2.0-dev",
    "0.2.2": "0.2.0-dev",
    "0.2.3": "0.2.0-dev",
    "0.2.4": "0.2.0-dev",
    "0.2.5": "0.2.1-dev",
    "0.2.6": "0.2.1-dev",
}


def check(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def nro_version(blob):
    check(blob[16:20] == b"NRO0", "NRO 文件头损坏")
    aset, = struct.unpack_from("<I", blob, 24)
    check(blob[aset:aset + 4] == b"ASET", "NRO 未包含资源段")
    pointer, size = struct.unpack_from("<QQ", blob, aset + 24)
    check(size == 0x4000 and aset + pointer + size <= len(blob), "NACP 位置异常")
    field = aset + pointer + 0x3060
    return blob[field:field + 16].split(b"\0", 1)[0].decode("ascii")


def verify_zip(filename, expected):
    with zipfile.ZipFile(filename) as z:
        names = z.namelist()
        check(len(names) == len(set(names)), f"{filename.name} 包含重复文件")
        missing = expected.keys() - set(names)
        extra = set(names) - expected.keys()
        check(not missing and not extra, f"{filename.name} 条目不符，缺失 {len(missing)}，多出 {len(extra)}")
        for name, local in expected.items():
            check(not local.is_symlink() and any(local.resolve().is_relative_to(scope)
                                               for scope in (ROOT, filename.parent)),
                  f"{name} 非有效项目内文件")
            check(z.read(name) == local.read_bytes(), f"{filename.name} 中的 {name} 与当前文件不一致")


def verify(dist):
    expected = re.search(r'const version\s*=\s*"([^"]+)"', (ROOT / "server/main.go").read_text("utf8"))[1]
    version = nro_version((dist / NRO).read_bytes())
    print(f"服务端源版本 {expected}，客户端 NACP {version}")
    check(SERVER_FOR_CLIENT.get(version) == expected, "本次客户端与服务端版本组合尚未核验")
    launcher = ROOT / "scripts/更新Switch程序.cmd"
    label = re.search(r"Switch Vault (\d+\.\d+\.\d+)", launcher.read_text("utf-8-sig"))
    check(label is not None and label[1] == version, "客户端更新工具版本缺失或与 NACP 不符")
    binary = (dist / ELF).read_bytes()
    check(binary[:6] == b"\x7fELF\x02\x01" and binary[18:20] == b"\x3e\x00",
          "服务端不是 Linux amd64 ELF")
    check(expected.encode("ascii") in binary, "服务端程序未包含本次构建版本")
    sums = dist / SUMMARY
    rows = sums.read_text("utf8").splitlines()
    hashes = {name: value for value, name in (row.split("  ", 1) for row in rows)}
    check(len(rows) == 5 and set(hashes) == {SD, LINUX, SOURCE, NRO, ELF}, "摘要清单条目不完整")
    for name, value in hashes.items():
        check(sha((dist / name).read_bytes()) == value, f"{name} 摘要不符")
    sd = {NRO: dist / NRO, CLIENT_NOTICE: ROOT / "client/THIRD_PARTY_NOTICES.txt"}
    verify_zip(dist / SD, sd)
    contents = {ELF: dist / ELF, "linux-amd64/Dockerfile": ROOT / "scripts/Dockerfile",
                "linux-amd64/vaultctl": ROOT / "scripts/vaultctl",
                "linux-amd64/THIRD_PARTY_NOTICES.txt": ROOT / "server/THIRD_PARTY_NOTICES.txt"}
    with tarfile.open(dist / LINUX) as archive:
        check(sorted(archive.getnames()) == sorted(contents), "Linux 包条目不符")
        for member in archive:
            executable = member.name in (ELF, "linux-amd64/vaultctl")
            check(member.isfile() and member.mode == (0o755 if executable else 0o644),
                  f"{member.name} 权限不正确")
            data = archive.extractfile(member).read()
            check(data == contents[member.name].read_bytes(), f"{member.name} 与程序目录不一致")
            if member.name.endswith("vaultctl"):
                check(b"\r" not in data and data.startswith(b"#!/usr/bin/env bash\n"), "vaultctl 需使用 LF 换行")
    files = [ROOT / n for n in (".gitignore", ".gitattributes", "go.mod", "go.sum", "assets.go",
                                "package.json", "package-lock.json", "README.md")]
    for folder in ("client", "web", "server", "scripts", "docs", "tests"):
        files.extend(f for f in (ROOT / folder).rglob("*") if f.is_file() and "__pycache__" not in f.parts)
    verify_zip(dist / SOURCE, {"switch-vault/" + p.relative_to(ROOT).as_posix(): p for p in files})
    outer = {**sd, SD: dist / SD, LINUX: dist / LINUX, SOURCE: dist / SOURCE, SUMMARY: sums,
             "家庭服务器.cmd": ROOT / "scripts/家庭服务器.cmd", "更新Switch程序.cmd": launcher,
             "scripts/deploy-switch.ps1": ROOT / "scripts/deploy-switch.ps1",
             "scripts/manage-server.ps1": ROOT / "scripts/manage-server.ps1"}
    outer.update({n: ROOT / "docs" / n for n in ("开始使用.html", "使用手册.md", "部署与维护.md", "测试报告.md", "安装兼容性.md")})
    verify_zip(dist / "switch-vault-preview.zip", outer)
    print("通过：版本、二进制格式、Linux 可执行位、许可证、归档内容及 SHA-256")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=ROOT / "dist")
    args = parser.parse_args()
    try:
        verify(args.dist.resolve())
    except (ValueError, OSError, tarfile.TarError, zipfile.BadZipFile, struct.error) as error:
        raise SystemExit(f"未通过：{error}") from None
