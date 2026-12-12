"""从已构建的干净源码生成用户包，默认不包含测试机配置或业务数据。"""
from pathlib import Path
import hashlib
import tarfile
import zipfile
import re

root=Path(__file__).resolve().parents[1]
dist=root/"dist"
client=dist/"switch/switch-vault"
linux=dist/"linux-amd64"

def digest(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()

def regular(p):
    if not p.is_file() or p.is_symlink() or not p.resolve().is_relative_to(root):
        raise RuntimeError("无效发行文件 "+str(p))

def zip_bundle(dst, pairs):
    with zipfile.ZipFile(dst,"w",zipfile.ZIP_DEFLATED,compresslevel=7) as z:
        for p,name in pairs:
            regular(p)
            z.write(p,name)
    with zipfile.ZipFile(dst) as z:
        if z.testzip() is not None:
            raise RuntimeError("ZIP 校验失败")
        if len(z.namelist())!=len(set(z.namelist())):
            raise RuntimeError("重复条目")

def source():
    selected=[root/name for name in (".gitignore",".gitattributes","go.mod","go.sum","assets.go","package.json","package-lock.json","README.md")]
    for sub in ("client","web","server","scripts","docs","tests"):
        for p in (root/sub).rglob("*"):
            if not p.is_file() or "__pycache__" in p.parts:
                continue
            rel=p.relative_to(root).as_posix()
            if p.suffix.lower() not in {".cpp",".hpp",".c",".h",".py",".cmd",".ps1",".js",".cjs",".css",".html",".svg",".go",".sql",".md",".png",".jpg",".sh",".txt",".json",".csv",".log"} and rel not in {"scripts/vaultctl","scripts/Dockerfile","docs/fixtures/save-v1-test.zip"}:
                raise RuntimeError("发现未声明的源文件 "+rel)
            if re.search(r"(?i)password|server\.(key|crt|json)|credential|\.env|^private[.-]",p.name) or any(part.lower() in {"private","backups","data","state"} for part in p.relative_to(root).parts):
                raise RuntimeError("请检查敏感文件 "+rel)
            selected.append(p)
    return [(p,"switch-vault/"+p.relative_to(root).as_posix()) for p in sorted(selected)]

sd=dist/"switch-vault-sd.zip"
svc=dist/"switch-vault-linux-amd64.tar.gz"
src=dist/"switch-vault-source.zip"
allin=dist/"switch-vault-preview.zip"
binaries=[client/"switch-vault.nro",linux/"switch-vault"]
zip_bundle(sd,[(client/n,"switch/switch-vault/"+n) for n in ("switch-vault.nro","THIRD_PARTY_NOTICES.txt")])
with tarfile.open(svc,"w:gz") as arc:
    for n in ("switch-vault","vaultctl","Dockerfile","THIRD_PARTY_NOTICES.txt"):
        p=linux/n
        regular(p)
        entry=arc.gettarinfo(str(p),"linux-amd64/"+n)
        entry.mode=0o755 if n in ("switch-vault","vaultctl") else 0o644
        with p.open("rb") as f:arc.addfile(entry,f)
with tarfile.open(svc) as arc:
    for p in arc:
        assert p.isfile() and hashlib.sha256(arc.extractfile(p).read()).hexdigest()==digest(linux/Path(p.name).name)
zip_bundle(src,source())
with zipfile.ZipFile(sd) as z:
    assert hashlib.sha256(z.read("switch/switch-vault/switch-vault.nro")).hexdigest()==digest(binaries[0])
items=[sd,svc,src]
checks=dist/"SHA256SUMS.txt"
checks.write_text("".join(digest(p)+"  "+p.relative_to(dist).as_posix()+"\n" for p in items+binaries),encoding="utf-8")
files=[(p,p.name) for p in items+[checks,root/"scripts/家庭服务器.cmd"]]
files.extend([(root/"scripts/更新Switch程序.cmd","更新Switch程序.cmd"),
              (root/"scripts/deploy-switch.ps1","scripts/deploy-switch.ps1"),
              (root/"scripts/manage-server.ps1","scripts/manage-server.ps1"),
              *[(client/n,"switch/switch-vault/"+n) for n in ("switch-vault.nro","THIRD_PARTY_NOTICES.txt")]])
files.extend((p,p.name) for p in [root/"docs"/name for name in ("开始使用.html","使用手册.md","部署与维护.md","测试报告.md","安装兼容性.md")])
zip_bundle(allin,files)
for p in [*binaries,*items,allin]:
    print(p.name,p.stat().st_size,digest(p))
