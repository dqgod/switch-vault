#Requires -Version 7.2
param([string]$Cache, [switch]$Offline, [switch]$FullTest, [switch]$ServerOnly)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location -LiteralPath $root
if (!$Cache) { $Cache=Join-Path $root 'dist\cache' }
New-Item -ItemType Directory -Force -Path $Cache,'dist\linux-amd64','dist\test' | Out-Null
$Cache=(Resolve-Path $Cache).Path
function Invoke-VaultBuild([string]$program,[string[]]$arguments){
    & $program @arguments
    if ($LASTEXITCODE -ne 0) {throw "构建或检查失败 $program ($LASTEXITCODE)"}
}
$env:GOTOOLCHAIN='go1.26.12'
$env:CGO_ENABLED='0'
$env:GOCACHE=Join-Path $Cache 'buildcache'
$env:GOMODCACHE=Join-Path $Cache 'mod'
$env:GOPROXY=if($Offline){'off'}else{'https://proxy.golang.org,https://goproxy.cn,direct'}
$env:GOOS='windows'
$env:GOARCH='amd64'
Invoke-VaultBuild go @('mod','verify')
Invoke-VaultBuild go @('test','-count=1','-cover','./server/...')
Invoke-VaultBuild go @('vet','./server/...')
Invoke-VaultBuild go @('build','-buildvcs=false','-trimpath','-o','dist/test/switch-vault.exe','./server')
$env:GOOS='linux'
Invoke-VaultBuild go @('build','-buildvcs=false','-trimpath','-ldflags','-s -w','-o','dist/linux-amd64/switch-vault','./server')
Copy-Item scripts/vaultctl,scripts/Dockerfile,server/THIRD_PARTY_NOTICES.txt dist/linux-amd64 -Force
Invoke-VaultBuild tar @('-czf','dist/switch-vault-linux-amd64.tar.gz','-C','dist','linux-amd64')
$net=@()
if($Offline){$net=@('--offline')}
if(!$ServerOnly){
    Invoke-VaultBuild python (@('-X','utf8','scripts/sdk.py','--cache',(Join-Path $Cache 'sdk'))+$net)
    Invoke-VaultBuild tar @('-a','-cf','dist/switch-vault-sd.zip','-C','dist','switch')
}
if($FullTest){
    Invoke-VaultBuild powershell.exe @('-NoProfile','-NonInteractive','-File','scripts/manage-server.ps1','-SelfTest')
    Invoke-VaultBuild powershell.exe @('-NoProfile','-NonInteractive','-File','tests/deploy-switch.test.ps1')
    Invoke-VaultBuild python (@('-X','utf8','client/tests/run.py','--cache',(Join-Path $Cache 'nsdk'))+$net)
    Invoke-VaultBuild python @('-B','-X','utf8','client/tests/frames/run.py','--cache',(Join-Path $Cache 'nsdk'))
    Invoke-VaultBuild python (@('-B','-X','utf8','client/tests/content_plan_test.py','--cache',(Join-Path $Cache 'nsdk'))+$net)
    Invoke-VaultBuild python @('-B','-X','utf8','client/tests/install_check.py')
    Invoke-VaultBuild python (@('-B','-X','utf8','client/tests/install_replay_test.py','--cache',(Join-Path $Cache 'nsdk'))+$net)
    Invoke-VaultBuild python (@('-X','utf8','client/tests/protocol.py','--server','dist/test/switch-vault.exe','--cache',(Join-Path $Cache 'nsdk'))+$net)
    # protocol.py 已按摘要准备好 TLS 和 ZIP 测试依赖。恢复用例只连接自己的回环实例。
    Invoke-VaultBuild python @('-B','-X','utf8','client/tests/offline_recovery.py','--cache',(Join-Path $Cache 'nsdk'),'--offline','--server','dist/test/switch-vault.exe')
    if(!(Test-Path node_modules/playwright-core) -and !$Offline){Invoke-VaultBuild npm.cmd @('ci','--no-audit','--no-fund','--ignore-scripts')}
    Invoke-VaultBuild node @('tests/web-e2e.cjs','dist/test/switch-vault.exe','dist/test/web')
    Invoke-VaultBuild node @('tests/guide.cjs','dist/test')
}
Get-FileHash -Algorithm SHA256 'dist/linux-amd64/switch-vault'
if (!$ServerOnly) {Get-FileHash -Algorithm SHA256 'dist/switch/switch-vault/switch-vault.nro'}
