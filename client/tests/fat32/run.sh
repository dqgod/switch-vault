#!/usr/bin/env bash
# Ubuntu / Linux 私有挂载与网络命名空间。只接受服务程序和离线编译的验证程序。
set -Eeuo pipefail
umask 077
ulimit -c 0
die() { echo "$*" >&2; exit 1; }
[[ $(id -u) == 0 ]] || die '需要创建临时私有挂载和网络命名空间的权限'
for bin in unshare stat setpriv mkfs.fat fsck.fat mount findmnt mountpoint umount ip python3 getent ps; do
    command -v "$bin" >/dev/null || die "缺少 $bin"
done
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
if [[ ${1:-} != "--inside" ]]; then
    [[ $# == 2 ]] || die '用法：sudo bash run.sh Linux服务程序 测试驱动'
    [[ -x $1 && -f $1 && -x $2 && -f $2 ]] || die '测试程序不可执行'
    exec unshare --mount --net --propagation private -- bash "$here/run.sh" --inside "$(realpath -e "$1")" "$(realpath -e "$2")"
fi
[[ $# == 3 && $(readlink /proc/self/ns/mnt) != "$(readlink /proc/1/ns/mnt)" &&
    $(readlink /proc/self/ns/net) != "$(readlink /proc/1/ns/net)" ]] || die '未隔离文件系统或网络'
[[ $(ls /sys/class/net | wc -l) -ge 1 && $(ip -o link show | wc -l) == 1 ]] || die '网络未隔离'
ip link set dev lo up
[[ $(findmnt -rnT /tmp -o FSTYPE) != tmpfs && ,$(findmnt -rnT /tmp -o OPTIONS), != *,noexec,* ]] || die '需要可执行的磁盘临时目录'
# 避免复用部署容器的默认 UID。只运行可信来源的本项目构建。
if getent passwd 56743 >/dev/null || getent group 56743 >/dev/null || ps -e -o uid= | grep -qxE '[ ]*56743'; then
    die '测试专用 UID 或 GID 正在使用'
fi
[[ $(df -B1 --output=avail /tmp | tail -1) -ge $((16*1024*1024*1024)) ]] || die '临时盘至少需要 16 GiB 可用空间'
root=$(mktemp -d /tmp/sv-fat32-XXXXXXXX)
[[ $(realpath "$root") =~ ^/tmp/sv-fat32-[a-zA-Z0-9]{8}$ ]] || die '隔离目录异常'
volume="$root/sdmc:"
image="$root/test.img"
cleanup() {
    cd /
    if mountpoint -q "$volume"; then
        umount -- "$volume" || { echo "卸载失败，保留测试目录 $root" >&2; return 1; }
    fi
    [[ $(realpath "$root") =~ ^/tmp/sv-fat32-[a-zA-Z0-9]{8}$ && ! -L $root &&
        ! -L $volume && ! -L $image ]] || die '隔离目录变化，拒绝清理'
    rm -rf --one-file-system -- "$root"
}
trap cleanup EXIT
chmod 755 "$root"
install -m 755 -- "$2" "$root/server"
install -m 755 -- "$3" "$root/driver"
install -m 644 -- "$here/fixture.py" "$here/check.py" "$root/"
install -d -m 700 -o 56743 -g 56743 -- "$root/state"
mkdir -- "$volume"
touch "$root/test-marker"
chmod 444 "$root/test-marker"
# -C 专门创建全新的普通文件。没有传入设备路径，镜像文件只能由本脚本创建。
[[ ! -e $image && ! -L $image ]] || die '意外的已有镜像'
mkfs.fat -C -F 32 -n SVTEST "$image" 10485760
[[ -f $image && ! -L $image && $(stat -c %s "$image") == 10737418240 ]] || die '测试镜像长度错误'
mount -t vfat -o loop,nodev,nosuid,noexec,uid=56743,gid=56743,umask=077 "$image" "$volume"
[[ $(findmnt -rn -M "$volume" -o FSTYPE) == vfat && $(stat -f -c %T "$volume") == msdos ]] || die '未挂载 FAT 卷'
cd "$root"
# 仅在私有网络的 127.0.0.1 运行。测试进程没有挂载、设备、管理权限。
setpriv --reuid=56743 --regid=56743 --clear-groups --no-new-privs --bounding-set=-all \
    env -i PATH=/usr/bin:/bin LC_ALL=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 python3 -B -u ./check.py
umount -- "$volume"
fsck.fat -n "$image"
cleanup
trap - EXIT
echo 'PASS FAT32 检查通过，独立卷已卸载，临时目录已清理'
