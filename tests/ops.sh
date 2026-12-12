#!/usr/bin/env bash
# Run only against a private, randomly named instance on the loopback adapter.
set -Eeuo pipefail
umask 077
[[ $(id -u) == 0 && -n ${1:-} ]] || { echo "用法：sudo bash tests/ops.sh 发行目录 [127.0.0.1] [18443]"; exit 2; }
tests=$(cd "$(dirname "$0")" && pwd)
initial=$(cd "${4:-$1}" && pwd -P)
cd "$1"
ip=${2:-127.0.0.1}
port=${3:-18443}
[[ $ip = 127.0.0.1 ]] || { echo "隔离测试仅允许回环地址"; exit 2; }
root=$(mktemp -d /tmp/sv-test-XXXXXXXX)
export SV_HOME="$root/home" SV_NAME="sv-test-${root: -8}"
SV_NAME=${SV_NAME,,}
export SV_DATA="$root/store" SV_BACKUPS="$root/archives"
cleanup(){
  if [[ $(docker inspect -f '{{index .Config.Labels "switch-vault.home"}}' "$SV_NAME" 2>/dev/null || :) = "$SV_HOME" ]]; then
    docker rm -f "$SV_NAME" >/dev/null
  fi
  for file in "$SV_HOME/image" "$root/initial-image"; do
    if [[ -f $file ]]; then
      tag=$(<"$file")
      [[ $tag =~ ^$SV_NAME:[a-f0-9]{20}$ ]] && docker image rm "$tag" >/dev/null 2>&1 || :
    fi
  done
  [[ $(realpath "$root") =~ ^/tmp/sv-test-[a-zA-Z0-9]{8}$ ]] && rm -rf -- "$root"
}
trap cleanup EXIT
"$initial/vaultctl" install "$ip" "$port"
cp "$SV_HOME/image" "$root/initial-image"
[[ $(stat -c %a "$SV_HOME/initial-password") == 600 && ! -e $SV_DATA/.initial ]]
[[ $(docker inspect -f '{{.HostConfig.RestartPolicy.Name}} {{.Config.User}} {{.HostConfig.ReadonlyRootfs}}' "$SV_NAME") == "unless-stopped 65532:65532 true" ]]
url="https://$ip:$port"
request(){
  curl --noproxy '*' -fsS --cacert "$SV_DATA/server.crt" -H "Origin: $url" -H 'Content-Type: application/json' "$@"
}
printf '{"password":"%s"}' "$(<"$SV_HOME/initial-password")" |
  request -c "$root/cookies" --data-binary @- "$url/api/v1/sessions" >/dev/null
request -b "$root/cookies" -d '{"name":"隔离测试"}' "$url/api/v1/profiles" >/dev/null
./vaultctl status
python3 "$tests/ops_data.py" seed "$port" "$root"
./vaultctl restart
./vaultctl stop
./vaultctl start
./vaultctl backup
[[ $(stat -c %a "$SV_DATA/last-backup.txt") == 644 ]]
grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$' "$SV_DATA/last-backup.txt"
request -b "$root/cookies" "$url/api/v1/settings" | grep -q '"lastBackupAt":"[0-9]'
archives=("$SV_BACKUPS"/*.tar)
./vaultctl restore "${archives[0]}" "$root/restored"
cmp "$SV_DATA/server.crt" "$root/restored/server.crt"
./vaultctl stop
image=$(<"$SV_HOME/image")
restore_id=$(docker run -d --user 65532:65532 --network bridge --rm --read-only --cap-drop ALL -p "127.0.0.1:$port:8443" --mount "type=bind,src=$root/restored,dst=/data" "$image" -data /data -ip "$ip" -listen :8443)
trap 'docker stop "$restore_id" >/dev/null || true; cleanup' EXIT
curl --noproxy '*' -fsS --retry 6 --retry-connrefused --cacert "$SV_DATA/server.crt" "$url/api/v1/health" >/dev/null
python3 "$tests/ops_data.py" restore "$port" "$root"
docker stop "$restore_id" >/dev/null
trap cleanup EXIT
./vaultctl start
if ./vaultctl restore "${archives[0]}" "$root/restored"; then echo "未拦截非空目标"; exit 1; fi
./vaultctl upgrade
./vaultctl verify
python3 "$tests/ops_data.py" restore "$port" "$root"
python3 - "$SV_DATA/vault.db" <<'PY'
from pathlib import Path
import sqlite3,sys
db=sqlite3.connect(Path(sys.argv[1]).as_uri()+"?mode=ro",uri=True)
assert db.execute("PRAGMA user_version").fetchone()==(2,)
assert db.execute("PRAGMA integrity_check").fetchone()==("ok",)
db.close()
print("PASS Linux schema v2 及升级后数据核对")
PY
request -b "$root/cookies" "$url/api/v1/profiles" | grep -q '隔离测试'
echo "PASS Linux Docker 生命周期、认证、持久化、备份与空目录恢复"
