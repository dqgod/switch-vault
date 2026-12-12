#Requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Package,
    [Parameter(Mandatory=$true)][string]$VerifyDirectory,
    [switch]$Deploy,
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$PreviousSha256,
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ExpectedSha256,
    [string]$ChecksumFile
)
$ErrorActionPreference = 'Stop'
$known = @(
    'f8dda5d3b1452993245e3c25d69ffbb21aa7713ac5dd89109ca2ad73a0d444a7', # 0.2.5
    '0ed3bc928eb34a76c5039f5be26494ead809e96c9d8bc76a844759fe4b82810b', # 0.2.4
    '7bf23604e0e8f750657e21f5ce7275e1cb0b6e8f30cd23789d56e6f43c600de0', # 0.2.4-rc1
    'dbd16ac7ecae40422c8e5c5741a113fb8976e0a86888985577d73187759f077a', # 0.2.3
    '9bfd981e577ae646e8503b0788be9bbb515acf229acbe9d602f5d76d5c43a24f', # 0.2.2
    '0db2682f9bac73626953607d91a5d63047b47407ce8b959d756e8d534187f7e0', # 0.2.1
    '1934f5c131e43b1146b6eb5373db414f43aa90bce330142db169302894d4dde9', # 0.2.0
    '013b0839dd217dae890dad77bff7ade78a52d481a34994578914857b0e9e487b', # 0.1.2
    '2226bbf14ebe9a762979057661e09793875b3ece14f49ce32d3fda8a04a46739'  # 0.1.0
)
if ($PreviousSha256) {
    if ($PreviousSha256 -notin $known) { throw '旧版摘要不在已核验清单中，已停止。' }
    $known = @($PreviousSha256.ToLowerInvariant())
}
$main = 'switch-vault.nro'
$notice = 'THIRD_PARTY_NOTICES.txt'
$packageRoot = (Resolve-Path -LiteralPath $Package).ProviderPath
if ((Split-Path -Leaf $packageRoot) -cne 'switch-vault' -or
    (Get-Item -LiteralPath $packageRoot).LinkType) { throw '请选择独立的 switch-vault 发行目录。' }
foreach ($file in Get-ChildItem -Force -LiteralPath $packageRoot) {
    if ($file.Name -cnotin @($main,$notice) -or $file.PSIsContainer -or $file.LinkType) {
        throw '发行目录中存在其他文件、目录或链接。为防止误传，已停止。'
    }
}
$binary = Join-Path $packageRoot $main
$noticeFile = Join-Path $packageRoot $notice
$hash = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
$noticeHash = if (Test-Path -LiteralPath $noticeFile -PathType Leaf) {
    (Get-FileHash -LiteralPath $noticeFile -Algorithm SHA256).Hash.ToLowerInvariant()
}
if ($ExpectedSha256 -and $hash -ne $ExpectedSha256) { throw '发行程序与预期摘要不符。' }
if ($ChecksumFile) {
    $rows = @(Get-Content -LiteralPath $ChecksumFile -Encoding UTF8 | Where-Object {
        $_ -cmatch '^[a-fA-F0-9]{64}  switch/switch-vault/switch-vault\.nro$'
    })
    if ($rows.Count -ne 1 -or $rows[0].Substring(0,64) -ne $hash) { throw '发行包的 SHA256SUMS 核对失败。' }
}
$blob = [IO.File]::ReadAllBytes($binary)
$ascii = [Text.Encoding]::ASCII
if ($blob.Length -lt 128 -or $ascii.GetString($blob,16,4) -cne 'NRO0') { throw 'NRO 文件损坏。' }
if ($Deploy) {
    $aset = [long][BitConverter]::ToUInt32($blob,24)
    if ($aset -lt 128 -or $aset + 40 -gt $blob.Length -or $ascii.GetString($blob,$aset,4) -cne 'ASET') {
        throw 'NRO 资源表无效。'
    }
    $ptr = [BitConverter]::ToUInt64($blob,$aset+24)
    if ($ptr -gt $blob.Length -or [BitConverter]::ToUInt64($blob,$aset+32) -ne 16384 -or
        $aset + $ptr + 16384 -gt $blob.Length -or
        $ascii.GetString($blob,$aset+$ptr,512).Split([char]0)[0] -cne 'Switch Vault' -or
        $ascii.GetString($blob,$aset+$ptr+0x3060,16).Split([char]0)[0] -cne '0.2.6') {
        throw '程序名称或版本不符。请选择 Switch Vault 0.2.6。'
    }
}
$checkRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($VerifyDirectory)
if ($checkRoot -notmatch '^[A-Za-z]:\\' -or ($checkRoot + '\').StartsWith(
    $packageRoot + '\',[StringComparison]::OrdinalIgnoreCase)) { throw '请使用发行目录以外的本机回读目录。' }

function New-VaultCheckDirectory {
    $path = Join-Path $checkRoot ([guid]::NewGuid().ToString('N'))
    return [IO.Directory]::CreateDirectory($path).FullName
}
function Get-VaultMtpItem($folder,[string]$label) {
    if ($null -eq $folder) { throw 'MTP 连接已断开。请重新打开 DBI MTP。' }
    $items = @($folder.Items() | Where-Object { $_.Name -ieq $label })
    if ($items.Count -gt 1 -or ($items.Count -eq 1 -and $items[0].Name -cne $label)) {
        throw "存在重名或大小写冲突，已停止。$label"
    }
    if ($items.Count -eq 1) { return $items[0] }
}
function Get-VaultApps {
    $device = Get-VaultMtpItem $shell.NameSpace(17) 'Switch'
    if (!$device) { throw '没有发现 Switch，请检查 USB 和 DBI MTP。' }
    $sd = Get-VaultMtpItem $device.GetFolder '1: SD Card'
    if (!$sd) { throw '未找到普通 SD 卡，已停止。' }
    $apps = Get-VaultMtpItem $sd.GetFolder 'switch'
    if (!$apps -or !$apps.GetFolder) { throw '普通 SD 卡下没有 switch 文件夹。' }
    return $apps.GetFolder
}
function Get-VaultProject {
    $entry = Get-VaultMtpItem (Get-VaultApps) 'switch-vault'
    if ($entry) {
        if (!$entry.GetFolder) { throw '项目路径与现有文件冲突。' }
        return $entry.GetFolder
    }
}
function Get-VaultReadback([string]$name) {
    $entry = $null
    for ($n=0; $n -lt 60; $n++) {
        $folder = Get-VaultProject
        if ($folder) { $entry = Get-VaultMtpItem $folder $name }
        if ($entry) { break }
        Start-Sleep -Milliseconds 500
    }
    if (!$entry -or $entry.IsFolder) { throw "未找到可核验的程序文件。$name" }
    $checkDir = New-VaultCheckDirectory
    $local = Join-Path $checkDir $name
    $shell.NameSpace($checkDir).CopyHere($entry,1556)
    $last = ''
    $stable = 0
    for ($n=0; $n -lt 90; $n++) {
        Start-Sleep -Milliseconds 350
        if (!(Test-Path -LiteralPath $local -PathType Leaf)) { continue }
        try {
            $candidate = (Get-FileHash -LiteralPath $local -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($candidate -eq $hash -or $candidate -in $known -or $candidate -eq $noticeHash) {
                return $candidate
            }
            if ($candidate -eq $last) { $stable++ } else { $stable=0; $last=$candidate }
            if ($stable -ge 8) { return $candidate }
        } catch { continue }
    }
    throw "回读超时。$name"
}
function Get-VaultStageName([string]$previous) {
    $tag = if ($previous) { $previous.Substring(0,12) } else { 'initial' }
    return 'switch-vault-stage-' + $tag + '-' + $hash.Substring(0,12) + '.nro'
}
function Get-VaultBackupName([string]$previous) {
    return 'switch-vault-backup-' + $previous.Substring(0,12) + '.nro'
}
function Copy-VaultLocal([string]$source,[string]$dest,[string]$expected) {
    [IO.File]::Copy($source,$dest,$false)
    if ((Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash -ne $expected) {
        throw '本机发行文件已变化，未发送该文件。'
    }
}
function Add-VaultFile([string]$source,[string]$name,[string]$expected) {
    $local = Join-Path (New-VaultCheckDirectory) $name
    Copy-VaultLocal $source $local $expected
    $folder = Get-VaultProject
    if (!$Deploy -or (Get-VaultMtpItem $folder $name)) { throw "目标已存在，已保留。$name" }
    # Require a vacant name. Never ask the provider to confirm overwrites for us.
    $folder.CopyHere($local,1548)
    if ((Get-VaultReadback $name) -ne $expected) { throw "回读摘要不符，保留现场。$name" }
}
function Rename-VaultProgram([string]$from,[string]$to,[string]$expected) {
    if (!$Deploy -or !$from.EndsWith('.nro') -or !$to.EndsWith('.nro') -or
        (Get-VaultReadback $from) -ne $expected) { throw "程序改名前核验失败，已停止。$from" }
    $folder = Get-VaultProject
    $source = Get-VaultMtpItem $folder $from
    if (!$source -or (Get-VaultMtpItem $folder $to)) { throw "改名目标不明确，未覆盖文件。$to" }
    $source.Name = $to
    for ($n=0; $n -lt 40; $n++) {
        Start-Sleep -Milliseconds 400
        $folder = Get-VaultProject
        if ((Get-VaultMtpItem $folder $to) -and !(Get-VaultMtpItem $folder $from)) {
            if ((Get-VaultReadback $to) -ne $expected) { throw "程序改名后摘要不符。$to" }
            return
        }
    }
    throw '未确认 MTP 改名结果，请检查连接并使用同一发行包重试。'
}
function Test-VaultNotices {
    if (!$noticeHash) { return }
    if (Get-VaultMtpItem (Get-VaultProject) $notice) {
        if ((Get-VaultReadback $notice) -ne $noticeHash) { throw '许可文件不一致，未覆盖该文件。' }
    } elseif ($Deploy) {
        Add-VaultFile $noticeFile $notice $noticeHash
    } else { throw '未找到许可文件。只读模式不会补写。' }
}

# Read-only by default. The only targets are the ordinary SD project and its
# own exact filenames. Never create, change or remove an unrelated entry.
$shell = New-Object -ComObject Shell.Application
$folder = Get-VaultProject
Write-Output "本机程序 SHA-256 $hash"
if (!$folder -and !$Deploy) { Write-Output '未找到项目目录。只读检查结束。'; return }
$old = ''
$stage = Get-VaultStageName ''
if (!$folder) {
    # Copy a fresh two-file snapshot under an inactive name. A complete but
    # interrupted first install can resume at the same verified staging point.
    $snapshot = [IO.Directory]::CreateDirectory((Join-Path (New-VaultCheckDirectory) 'switch-vault')).FullName
    Copy-VaultLocal $binary (Join-Path $snapshot $stage) $hash
    if ($noticeHash) { Copy-VaultLocal $noticeFile (Join-Path $snapshot $notice) $noticeHash }
    $apps = Get-VaultApps
    if (Get-VaultMtpItem $apps 'switch-vault') { throw '项目目录已出现，已停止。' }
    $apps.CopyHere($shell.NameSpace($snapshot).Self,1548)
    if ((Get-VaultReadback $stage) -ne $hash) { throw '初装暂存不完整，请保留现场。' }
    if ($noticeHash -and (Get-VaultReadback $notice) -ne $noticeHash) { throw '许可文件核验失败。' }
} elseif (Get-VaultMtpItem $folder $main) {
    $old = Get-VaultReadback $main
    Write-Output "当前主程序 SHA-256 $old"
    if ($old -eq $hash) { Test-VaultNotices; Write-Output '当前程序已回读核验，无需更新。'; return }
    if (!$Deploy) { Write-Output '只读检查结束，未更新程序。'; return }
    if ($old -notin $known) { throw '未识别原程序版本，已保留所有文件。' }
    $backup = Get-VaultBackupName $old
    $stage = Get-VaultStageName $old
    if (Get-VaultMtpItem $folder $backup) { throw "备份名已存在，已停止。$backup" }
    if (!(Get-VaultMtpItem $folder $stage)) { Add-VaultFile $binary $stage $hash }
    if ((Get-VaultReadback $stage) -ne $hash) { throw '发现内容不符的暂存文件，未更改主程序。' }
    Test-VaultNotices
} else {
    if (!$Deploy) { Write-Output '主程序缺失，可能有未完成的更新。只读检查结束。'; return }
    $pending = @()
    foreach ($candidate in @('') + $known) {
        $name = Get-VaultStageName $candidate
        if (Get-VaultMtpItem $folder $name) { $pending += $candidate }
    }
    if ($pending.Count -ne 1) { throw '缺少可确认的更新记录或存在冲突，已保留所有文件。' }
    $old = $pending[0]
    $stage = Get-VaultStageName $old
    if ((Get-VaultReadback $stage) -ne $hash) { throw '暂存程序摘要不符，未更改文件。' }
    if ($old) {
        $backup = Get-VaultBackupName $old
        if ((Get-VaultReadback $backup) -ne $old) { throw '未确认旧版备份，保留现场。' }
    } elseif (@($folder.Items() | Where-Object { $_.Name -cnotin @($stage,$notice) }).Count -gt 0) {
        throw '未完成的初装目录内有其他文件，已停止。'
    }
    Test-VaultNotices
}
try {
    if ($old -and (Get-VaultMtpItem (Get-VaultProject) $main)) {
        Rename-VaultProgram $main $backup $old
        Write-Output "旧版程序保留在 $backup"
    }
    Rename-VaultProgram $stage $main $hash
    Write-Output "VERIFIED sdmc:/switch/switch-vault/switch-vault.nro $hash"
} catch {
    $failed = $_
    # If activation failed, restore only a proven old binary to a vacant slot.
    # A disconnect instead leaves the verified stage and backup for a retry.
    if ($old) {
        try {
            $folder = Get-VaultProject
            if ($folder -and !(Get-VaultMtpItem $folder $main) -and (Get-VaultMtpItem $folder $backup)) {
                Rename-VaultProgram $backup $main $old
                Write-Warning '新版未启用，已回读核验并恢复旧版程序。'
            }
        } catch { Write-Warning '无法确认回退结果。请保留所有文件，用同一发行包重试。' }
    }
    throw $failed
}
