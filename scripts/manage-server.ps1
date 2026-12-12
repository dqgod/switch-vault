#Requires -Version 5.1
[CmdletBinding()]
param([switch]$SelfTest)
$ErrorActionPreference = 'Stop'

function New-VaultTarget {
    param([string]$Address,[string]$WebPort,[string]$Account,[string]$AliasName,[string]$ServerRoot)
    # All fields are revalidated on every load and before constructing SSH arguments.
    if ($Address -cnotmatch '\A(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2})){3}\z') {
        throw '请填写完整的局域网 IPv4 地址。'
    }
    $octets = [int[]]($Address.Split('.'))
    if (($octets -gt 255).Count -or !($octets[0] -eq 10 -or
            ($octets[0] -eq 172 -and $octets[1] -ge 16 -and $octets[1] -le 31) -or
            ($octets[0] -eq 192 -and $octets[1] -eq 168))) {
        throw '仅支持家庭局域网地址，请检查服务器 IP。'
    }
    if (!$WebPort) { $WebPort='8443' }
    if ($WebPort -cnotmatch '\A[1-9][0-9]{0,4}\z' -or [int]$WebPort -gt 65535) {
        throw '网页端口应为 1 到 65535 的整数。'
    }
    if ($Account -and $Account -cnotmatch '\A[A-Za-z_][A-Za-z0-9_-]{0,31}\z') {
        throw '请只填写 Linux 用户名。请勿在此输入密码、地址或 SSH 命令。'
    }
    if ($AliasName -and $AliasName -cnotmatch '\A[A-Za-z0-9][A-Za-z0-9_.-]{0,62}\z') {
        throw 'SSH 别名只可用英文字母、数字、点、下划线和短横线，并以字母或数字开头。'
    }
    if (!$ServerRoot) { $ServerRoot='/opt/switch-vault' }
    if ($ServerRoot.Length -gt 240 -or $ServerRoot -cnotmatch '\A(?:/[A-Za-z0-9_][A-Za-z0-9_.-]{0,63})+\z') {
        throw 'SV_HOME 需要 Linux 绝对路径。目录名请用字母、数字、下划线、点或短横线，不可包含空格或上级目录。'
    }
    [pscustomobject][ordered]@{
        ip=$Address; port=[int]$WebPort; user=$Account; alias=$AliasName; svHome=$ServerRoot
    }
}

function ConvertTo-VaultTarget($Record) {
    if ($null -eq $Record -or ($Record.PSObject.Properties.Name -join ',') -eq '') { throw '本地连接资料为空。' }
    foreach ($key in @('ip','user','alias','svHome')) {
        if ($Record.$key -isnot [string]) { throw '本地连接资料不完整。' }
    }
    if ($Record.port -isnot [int] -and $Record.port -isnot [long]) { throw '本地端口格式错误。' }
    New-VaultTarget $Record.ip $Record.port $Record.user $Record.alias $Record.svHome
}
function Get-VaultUrl($Target) {
    $checked = ConvertTo-VaultTarget $Target
    return 'https://' + $checked.ip + ':' + $checked.port + '/'
}
function Get-VaultSshArguments($Target,[string]$Action) {
    $checked = ConvertTo-VaultTarget $Target
    if ($Action -cnotin @('status','initial','start','stop','restart','backup')) {
        throw '不支持的服务器操作。'
    }
    $destination = if ($checked.alias) { $checked.alias } else { $checked.ip }
    if ($checked.user) { $destination = $checked.user + '@' + $destination }
    $root = $checked.svHome
    # Only use the existing, trusted OpenSSH login. Match the installed IP and
    # port before any command so an old alias cannot select another instance.
    $prefix = 'if [ $(id -u) = 0 ]; then sv=; else sv=''sudo -n --''; fi; ' +
        '$sv sed -n 1p ' + $root + '/instance | grep -Fxq -- ' + $checked.ip +
        ' && $sv sed -n 2p ' + $root + '/instance | grep -Fxq -- ' + $checked.port + ' || exit 65; '
    if ($Action -ceq 'initial') {
        $remote = $prefix + '$sv test ! -L ' + $root + '/initial-password && $sv cat -- ' + $root + '/initial-password'
    } else {
        $remote = $prefix + '$sv env SV_HOME=' + $root + ' ' + $root + '/vaultctl ' + $Action
    }
    @('-n','-T','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes',
      '-o','UpdateHostKeys=no','-o','VerifyHostKeyDNS=no',
      '-o','UserKnownHostsFile=~/.ssh/known_hosts','-o','GlobalKnownHostsFile=none',
      '-o','PasswordAuthentication=no','-o','PermitLocalCommand=no',
      '-o','ClearAllForwardings=yes','-o','ForwardAgent=no','-o','ForwardX11=no',
      '-o','ProxyCommand=none','-o','ControlPath=none','-o','ConnectTimeout=8',
      '-o',('HostName=' + $checked.ip),$destination,$remote)
}
function Get-VaultFingerprint([string[]]$Lines) {
    $fingerprints = @($Lines | Where-Object { $_ -match '\ASHA256 Fingerprint=(?:[A-F0-9]{2}:){31}[A-F0-9]{2}\z' })
    if ($fingerprints.Count -ne 1) { throw '无法核对当前证书。请先检查服务是否启动。' }
    $fingerprints[0].Split('=')[1]
}

# The offline mode intentionally returns before resolving user directories,
# opening configuration files, locating SSH or initializing any network client.
if ($SelfTest) {
    $count = 0
    function Confirm-VaultTest([bool]$Ok) {
        if (!$Ok) { throw "自测未通过，序号 $($script:count + 1)" }
        $script:count++
    }
    function Confirm-VaultRejection([scriptblock]$Block) {
        $refused = $false
        try { $null = & $Block } catch { $refused = $true }
        Confirm-VaultTest $refused
    }
    $sample = New-VaultTarget '10.0.0.2'
    Confirm-VaultTest ((Get-VaultUrl $sample) -ceq 'https://10.0.0.2:8443/')
    Confirm-VaultTest ($sample.svHome -ceq '/opt/switch-vault')
    $alternate = New-VaultTarget '172.31.0.8' '9443' 'test_user' 'lan-box' '/srv/vault-a'
    $serialized = ConvertTo-Json -InputObject $alternate -Compress
    $parsed = ConvertTo-VaultTarget (ConvertFrom-Json -InputObject $serialized)
    Confirm-VaultTest ((Get-VaultUrl $parsed) -ceq 'https://172.31.0.8:9443/')
    Confirm-VaultTest ($serialized -notmatch 'password|secret|private|token')
    foreach ($op in @('status','initial','start','stop','restart','backup')) {
        $argv = @(Get-VaultSshArguments $parsed $op)
        Confirm-VaultTest ($argv[-2] -ceq 'test_user@lan-box' -and $argv -contains 'HostName=172.31.0.8')
        Confirm-VaultTest ($argv -contains 'BatchMode=yes' -and $argv -contains 'StrictHostKeyChecking=yes' -and
            $argv -contains 'UpdateHostKeys=no' -and $argv -contains 'UserKnownHostsFile=~/.ssh/known_hosts')
        Confirm-VaultTest ($argv[-1].Contains('/srv/vault-a/instance') -and $argv[-1].Contains('9443') -and
            ($argv[-1].Contains('/initial-password') -eq ($op -eq 'initial')))
    }
    foreach ($bad in @('0.0.0.0','127.0.0.1','8.8.8.8','172.32.1.2','10.256.0.2','10.0.1','10.0.0.02','10.0.1.1;whoami')) {
        Confirm-VaultRejection { New-VaultTarget $bad }
    }
    foreach ($bad in @('0','65536','22 -o','44.5')) {
        Confirm-VaultRejection { New-VaultTarget $sample.ip $bad }
    }
    foreach ($bad in @('-o','user@box','bad;exit','$(id)',"x§ny",'x y')) {
        Confirm-VaultRejection { New-VaultTarget $sample.ip 8443 $bad }
        Confirm-VaultRejection { New-VaultTarget $sample.ip 8443 '' $bad }
    }
    foreach ($bad in @('/','/tmp/../etc','/x y','/usr/bin;id','/a/$x',"/a§n")) {
        Confirm-VaultRejection { New-VaultTarget $sample.ip 8443 '' '' $bad }
    }
    Confirm-VaultRejection { Get-VaultSshArguments $sample 'stop;id' }
    $parsed.svHome = '/a|b'
    Confirm-VaultRejection { Get-VaultSshArguments $parsed 'initial' }
    $dummy = ('AB:' * 31) + 'CD'
    Confirm-VaultTest ((Get-VaultFingerprint @('running',('sha256 Fingerprint=' + $dummy))) -ceq $dummy)
    Confirm-VaultRejection { Get-VaultFingerprint @('wrong') }
    Write-Output "PASS $count 次离线自测。没有读取或写入用户配置，也没有调用 SSH。"
    return
}

function Get-VaultSshExecutable {
    # Do not search the current directory, the untrusted package or PATH.
    $windows = Join-Path $env:SystemRoot 'System32\OpenSSH\ssh.exe'
    if (Test-Path -LiteralPath $windows -PathType Leaf) { return $windows }
    foreach ($key in @('HKLM:\SOFTWARE\GitForWindows','HKLM:\SOFTWARE\WOW6432Node\GitForWindows')) {
        $git = (Get-ItemProperty -LiteralPath $key -Name InstallPath -ErrorAction SilentlyContinue).InstallPath
        if ($git -notmatch '^[A-Za-z]:\\') { continue }
        $registered = Join-Path $git 'usr\bin\ssh.exe'
        if (Test-Path -LiteralPath $registered -PathType Leaf) { return $registered }
    }
    throw '未找到 Windows OpenSSH 客户端或系统安装的 Git for Windows。仍可用选项 2 打开网页。'
}
function Invoke-VaultRemote($Target,[string]$Action) {
    $argv = @(Get-VaultSshArguments $Target $Action)
    $sshExe = Get-VaultSshExecutable
    $output = & $sshExe @argv
    if ($LASTEXITCODE -eq 65) { throw '服务器实例地址或端口不符，或当前账户没有管理权限。请用选项 8 核对设置。' }
    if ($LASTEXITCODE -ne 0) {
        throw '操作未完成。请确认已通过可信途径核对 SSH 主机、保存到 known_hosts，并使用有管理权限的免密登录。不要忽略主机密钥警告。'
    }
    return $output
}
function Read-VaultTarget {
    while ($true) {
        try {
            Write-Host ''
            Write-Host '请填写家庭服务器资料。这里只保存连接设置，不保存密码。'
            $ip = (Read-Host '服务器局域网 IPv4 地址，输入 0 取消').Trim()
            if ($ip -eq '0') { return }
            $port = (Read-Host '网页端口，回车使用 8443').Trim()
            $user = (Read-Host 'SSH 用户名，回车沿用已有 SSH 设置').Trim()
            $aliasName = (Read-Host '已配置的 SSH 别名，可直接回车跳过').Trim()
            $dir = (Read-Host 'Linux 安装目录 SV_HOME，回车使用 /opt/switch-vault').Trim()
            $candidate = New-VaultTarget $ip $port $user $aliasName $dir
            Show-VaultTarget $candidate
            if ((Read-Host '保存并切换到该服务器吗？输入 Y 确认') -eq 'Y') { return $candidate }
            return
        } catch { Write-Warning $_.Exception.Message }
    }
}
function Show-VaultTarget($Target) {
    $argv = @(Get-VaultSshArguments $Target 'status')
    Write-Host "网页  $(Get-VaultUrl $Target)"
    Write-Host "管理  $($argv[-2])    安装目录  $($Target.svHome)"
}
function Save-VaultTarget($Target) {
    $safe = ConvertTo-VaultTarget $Target
    $folder = [IO.Directory]::CreateDirectory((Split-Path -Parent $config))
    if ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw '配置目录不能是链接。' }
    $temp = Join-Path $folder.FullName ([guid]::NewGuid().ToString('N') + '.tmp')
    [IO.File]::WriteAllText($temp, (ConvertTo-Json -InputObject $safe -Compress), [Text.Encoding]::UTF8)
    if ([IO.File]::Exists($config)) {
        if ((Get-Item -LiteralPath $config).LinkType) { throw '配置文件不能是链接。' }
        [IO.File]::Replace($temp, $config, [NullString]::Value)
    } else {
        [IO.File]::Move($temp,$config)
    }
}
function Show-VaultLogin($Target) {
    if ([Console]::IsOutputRedirected -or [Console]::IsInputRedirected) { throw '请在本机交互窗口中查看初始密码。' }
    $status = @(Invoke-VaultRemote $Target 'status')
    $fp = Get-VaultFingerprint $status
    Write-Host '服务器当前 HTTPS 证书 SHA-256 指纹'
    Write-Host $fp
    Write-Host '请核对浏览器中的证书。初始密码只在尚未修改密码时有效。'
    if ((Read-Host '确认旁边无人、未录屏，输入 Y 显示初始密码') -ne 'Y') { return }
    $lines = @(Invoke-VaultRemote $Target 'initial')
    if ($lines.Count -ne 1 -or $lines[0] -cnotmatch '\A[0-9a-fA-F]{32}\z') {
        throw '未找到有效的初始密码，请使用已设置的管理员密码。'
    }
    [Console]::WriteLine('初始密码  ' + $lines[0])
    $lines = $null
    $null = Read-Host '首次登录后请立即更改密码。按回车关闭提示'
    Clear-Host
}

$config = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'SwitchVault\server.json'
$current = $null
if (Test-Path -LiteralPath $config -PathType Leaf) {
    try {
        $file = Get-Item -LiteralPath $config
        if ($file.LinkType -or $file.Length -gt 4096) { throw 'Invalid local profile' }
        $current = ConvertTo-VaultTarget (ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($config)))
    } catch { Write-Warning '本机的连接设置无效，请重新填写。' }
}
if (!$current) {
    $current = Read-VaultTarget
    if (!$current) { return }
    Save-VaultTarget $current
}
$commands = @{'3'='status';'4'='backup';'5'='start';'6'='restart';'7'='stop'}
$labels = @{'4'='暂停服务并执行备份';'5'='启动服务';'6'='重启服务，传输会中断';'7'='停止服务，所有设备将断开'}
while ($true) {
    Write-Host ''
    Write-Host 'Switch Vault    家庭服务器' -ForegroundColor Cyan
    Show-VaultTarget $current
    Write-Host ' 1  核对证书指纹并查看初始密码      2  打开管理网页'
    Write-Host ' 3  检查服务                        4  备份服务器'
    Write-Host ' 5  启动服务                        6  重启服务'
    Write-Host ' 7  停止服务                        8  切换服务器或修改设置'
    Write-Host ' 0  退出'
    $choice = (Read-Host '输入数字后按回车').Trim()
    try {
        if ($choice -eq '0') { break }
        if ($choice -eq '1') { Show-VaultLogin $current; continue }
        if ($choice -eq '2') { Start-Process -FilePath (Get-VaultUrl $current); continue }
        if ($choice -eq '8') {
            $next = Read-VaultTarget
            if ($next) { Save-VaultTarget $next; $current=$next }
            continue
        }
        if (!$commands.ContainsKey($choice)) { Write-Warning '请输入 0 至 8。'; continue }
        if ($labels.ContainsKey($choice)) {
            Write-Host "目标  $(Get-VaultUrl $current)    $($current.svHome)"
            if ((Read-Host "即将$($labels[$choice])。输入 Y 确认") -ne 'Y') { continue }
        }
        Invoke-VaultRemote $current $commands[$choice] | ForEach-Object { Write-Host $_ }
    } catch { Write-Warning $_.Exception.Message }
}
