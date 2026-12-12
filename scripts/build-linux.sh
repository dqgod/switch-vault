#!/usr/bin/env bash
# 从任意位置调用，独立打包内嵌网页的 Linux 服务。
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
export CGO_ENABLED=0
export GOTOOLCHAIN="${GOTOOLCHAIN:-go1.26.12}"
command -v go >/dev/null || { echo '未安装 Go 工具链' >&2; exit 1; }
go mod download
go mod verify
go test -count=1 ./server/...
go vet ./server/...
mkdir -p dist/linux-amd64
GOOS=linux GOARCH=amd64 go build -trimpath -buildvcs=false -ldflags='-s -w' -o dist/linux-amd64/switch-vault ./server
install -m 755 scripts/vaultctl dist/linux-amd64/vaultctl
install -m 644 scripts/Dockerfile server/THIRD_PARTY_NOTICES.txt dist/linux-amd64/
chmod 755 dist/linux-amd64/switch-vault
tar -czf dist/switch-vault-linux-amd64.tar.gz -C dist linux-amd64/{switch-vault,vaultctl,Dockerfile,THIRD_PARTY_NOTICES.txt}
(cd dist && sha256sum linux-amd64/switch-vault switch-vault-linux-amd64.tar.gz)
