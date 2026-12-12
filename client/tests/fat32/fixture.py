"""G2-01 原包传输专用的惰性 PFS0 样本，全程只生成字节，不访问设备或文件。

仅供隔离测试服务使用。合成 Title ID 为 010000000000F000。三个内容项都
是无效的测试数据，没有真实程序、二进制 CNMT 或票据。通过服务端的目录、
XML 与摘要检查只能证明可测试传输，不能用于安装验证，不得进入真实游戏库。

调用 blocks() 流式产生已知摘要的测试样本。
每次 blocks() 从头产生相同的 4 MiB 块，末块恰好 3 字节。首块以 PFS0
开始，故第 0 号标记位于 16 KiB 处。之后每个 4 MiB 边界的前 3 字节都是
小端块号。每块其余内容来自带位置的 SHAKE-128 流，非周期填零，错位、
丢失或重复都可用整包摘要核对。内存占用与块大小成正比。
"""
from hashlib import sha256, shake_128
from struct import pack

TOTAL = (4 << 30) + 3
_BLOCK = 4 << 20
_PREFIX = 16 << 10
_TITLE = "010000000000F000"
# 由 _sha(_program(TOTAL)) 独立算出。流式上传时再复核，避免开始前额外遍历 8 GiB。
_PROGRAM_SHA = "dfda096541239afcbe19892946cd8581b0bca431440a6ec57028a5b14265ff57"


def _program(total):
    """首块让出目录、XML 和两个占位项，后续标记按整包偏移对齐。"""
    for index, start in enumerate(range(0, total, _BLOCK)):
        offset = max(start, _PREFIX)
        length = min(start + _BLOCK, total) - offset
        marker = pack("<IQ", index, offset) + b"Switch Vault / G2-01 / inert test data\0"
        if length <= len(marker):
            yield marker[:length]
        else:
            yield marker + shake_128(marker).digest(length - len(marker))


def _sha(parts):
    h = sha256()
    for part in parts:
        h.update(part)
    return h.hexdigest()


def _prefix(total, program_sha):
    # 固定大小的前缀使 Program 长度、摘要与 XML 长度之间没有循环依赖。
    meta = b"Switch Vault / invalid metadata / test only".ljust(4096, b"M")
    control = b"Switch Vault / invalid control / test only".ljust(4096, b"C")
    content = [
        ("Meta", len(meta), sha256(meta).hexdigest()),
        ("Control", len(control), sha256(control).hexdigest()),
        ("Program", total - _PREFIX, program_sha),
    ]
    rows = []
    names = bytearray()
    xml = ["<ContentMeta><Type>Application</Type>", f"<Id>0x{_TITLE}</Id><Version>0</Version>"]
    manifest_name = b"synthetic.cnmt.xml\0"
    names.extend(manifest_name)
    offset = 0
    for kind, size, digest in content:
        cid = digest[:32]
        suffix = ".cnmt.nca" if kind == "Meta" else ".nca"
        rows.append((offset, size, len(names)))
        names.extend((cid + suffix).encode("ascii") + b"\0")
        offset += size
        xml.append(f"<Content><Id>{cid}</Id><Type>{kind}</Type><Size>{size}</Size>"
                   f"<Hash>{digest}</Hash></Content>")
    xml.append("</ContentMeta>")
    count = 1 + len(rows)
    header = pack("<4sIII", b"PFS0", count, len(names), 0)
    room = _PREFIX - len(header) - 24 * count - len(names) - len(meta) - len(control)
    manifest = "".join(xml).encode("ascii").ljust(room, b" ")
    directory = pack("<QQII", 0, room, 0, 0)
    for offset, size, name in rows:
        directory += pack("<QQII", room + offset, size, name, 0)
    result = header + directory + names + manifest + meta + control
    if len(result) != _PREFIX:
        raise ValueError("测试归档目录超出固定前缀")
    return result


def blocks():
    """在同一轮流式传输中核对 Program，调用方还要独立验证整包摘要。"""
    h = sha256()
    for index, part in enumerate(_program(TOTAL)):
        h.update(part)
        yield part if index else _prefix(TOTAL, _PROGRAM_SHA) + part
    if h.hexdigest() != _PROGRAM_SHA:
        raise RuntimeError("合成 Program 数据有变化")
