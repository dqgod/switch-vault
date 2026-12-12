#Requires -Version 5.1
# powershell.exe -NoProfile -File tests\deploy-switch.test.ps1
# Only inert byte arrays and an in-memory device tree are used. The Shell COM
# factory is replaced and checked before the script under test is compiled.
$ErrorActionPreference = 'Stop'
if ($MyInvocation.InvocationName -eq '.') { throw 'Run this test as a separate script.' }

class VaultTestFolder {
    [System.Collections.ArrayList]$Entries = [System.Collections.ArrayList]::new()
    [string]$Self
    VaultTestFolder([string]$path) { $this.Self = $path }
    [object[]]Items() { return $this.Entries.ToArray() }
    [void]File([string]$name,[string]$source) {
        if ($this.Entries.Name -contains $name) { throw 'Unexpected file overwrite' }
        $this.Entries.Add([pscustomobject]@{ Name=$name; IsFolder=$false; File=$source })
    }
    [VaultTestFolder]Folder([string]$name) {
        if ($this.Entries.Name -contains $name) { throw 'Unexpected folder collision' }
        $child = [VaultTestFolder]::new('')
        $this.Entries.Add([pscustomobject]@{ Name=$name; IsFolder=$true; GetFolder=$child })
        return $child
    }
    [void]CopyHere([object]$src,[int]$flags) {
        if ($this.Self) {
            if ($flags -ne 1556) { throw 'Unexpected local readback mode' }
            [IO.File]::Copy($src.File,(Join-Path $this.Self $src.Name))
            return
        }
        if ($flags -ne 1548) { throw 'Add operation must not consent to overwrite' }
        if ([IO.Directory]::Exists($src)) {
            $sub = $this.Folder([IO.Path]::GetFileName($src))
            foreach ($file in [IO.Directory]::GetFiles($src)) {
                $sub.File([IO.Path]::GetFileName($file),$file)
            }
        } else {
            $this.File([IO.Path]::GetFileName($src),$src)
        }
    }
}
class VaultTestShell {
    [VaultTestFolder]$Root = [VaultTestFolder]::new('')
    [VaultTestFolder]Lookup([object]$key) {
        if ($key -eq 17) { return $this.Root }
        return [VaultTestFolder]::new([string]$key)
    }
}
function Start-Sleep([int]$Milliseconds) {}
function Confirm-VaultCase([bool]$ok,[string]$label) {
    if (!$ok) { throw "FAILED $label" }
    $script:passed++
    Write-Output "OK $script:passed $label"
}
function Reset-VaultTree([switch]$Absent) {
    $script:testShell = [VaultTestShell]::new()
    $script:appsDir = $testShell.Root.Folder('Switch').Folder('1: SD Card').Folder('switch')
    $script:projectDir = if (!$Absent) { $appsDir.Folder('switch-vault') }
}
function Get-VaultTestSource([string]$filename='switch-vault.nro') {
    $entry = @($projectDir.Entries | Where-Object { $_.Name -ceq $filename })
    if ($entry.Count -eq 1) { return $entry[0].File }
    return ''
}
function Invoke-VaultCase([switch]$ReadOnly,[switch]$Reject,[string]$Only) {
    $extra = @{}
    if ($Only) { $extra.PreviousSha256 = $Only }
    $errorSeen = $false
    try {
        $null = & $runner -Package $packagePath -VerifyDirectory $temp -Deploy:(!$ReadOnly) `
            -ExpectedSha256 $targetHash -ChecksumFile $checksum @extra
    } catch {
        if (!$Reject) { throw }
        $errorSeen = $true
    }
    if ($errorSeen -ne [bool]$Reject) { throw 'Expected deployment to be refused' }
}

$scriptText = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\scripts\deploy-switch.ps1') -Raw -Encoding UTF8
if (!$scriptText.Contains('$shell = New-Object -ComObject Shell.Application') -or
    !$scriptText.Contains('$source.Name = $to')) { throw 'Update test adapters before running' }
$scriptText = $scriptText.Replace('New-Object -ComObject Shell.Application','$testShell').Replace('.NameSpace(','.Lookup(')
$scriptText = $scriptText.Replace('$source.Name = $to',
    'if ($simulateFailure -and $from.StartsWith("switch-vault-stage-")) { throw "Injected fault" }; $source.Name = $to')
if ($scriptText -match 'ComObject|Shell\.Application|\.NameSpace\(|Invoke-Expression|https?://') {
    throw 'Refusing to run without complete isolation'
}
$passed = 0
$simulateFailure = $false
$base = (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).ProviderPath
if ($base -notmatch '^[a-zA-Z]:\\') { throw 'This test requires a local temporary directory.' }
$temp = [IO.Directory]::CreateDirectory((Join-Path $base ('sv-test-' + [guid]::NewGuid().ToString('N')))).FullName
try {
    $mainName = 'switch-vault.nro'
    $packagePath = [IO.Directory]::CreateDirectory((Join-Path $temp 'switch-vault')).FullName
    $target = Join-Path $packagePath $mainName
    $foreign = Join-Path $packagePath 'THIRD_PARTY_NOTICES.txt'
    $checksum = Join-Path $temp 'SHA256SUMS.txt'
    # An inert resource header, not an executable. Fail if the real deploy
    # script does not check the program name and the current release version.
    $blob = [byte[]]::new(128+64+16384)
    [Text.Encoding]::ASCII.GetBytes('NRO0').CopyTo($blob,16)
    [BitConverter]::GetBytes([uint32]128).CopyTo($blob,24)
    [Text.Encoding]::ASCII.GetBytes('ASET').CopyTo($blob,128)
    [BitConverter]::GetBytes([uint64]64).CopyTo($blob,128+24)
    [BitConverter]::GetBytes([uint64]16384).CopyTo($blob,128+32)
    [Text.Encoding]::ASCII.GetBytes('Switch Vault').CopyTo($blob,192)
    [Text.Encoding]::ASCII.GetBytes('0.2.6').CopyTo($blob,192+0x3060)
    [IO.File]::WriteAllBytes($target,$blob)
    [IO.File]::WriteAllText($foreign,'inert notices')
    $targetHash = (Get-FileHash -LiteralPath $target).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText($checksum,"$targetHash  switch/switch-vault/switch-vault.nro")

    # Assert that each actual release hash is allowlisted. Substitute the
    # corresponding inert fixture digest only in this isolated script block.
    $versions = [ordered]@{
        '0.1.0' = '2226bbf14ebe9a762979057661e09793875b3ece14f49ce32d3fda8a04a46739'
        '0.1.2' = '013b0839dd217dae890dad77bff7ade78a52d481a34994578914857b0e9e487b'
        '0.2.0' = '1934f5c131e43b1146b6eb5373db414f43aa90bce330142db169302894d4dde9'
        '0.2.1' = '0db2682f9bac73626953607d91a5d63047b47407ce8b959d756e8d534187f7e0'
        '0.2.2' = '9bfd981e577ae646e8503b0788be9bbb515acf229acbe9d602f5d76d5c43a24f'
        '0.2.3' = 'dbd16ac7ecae40422c8e5c5741a113fb8976e0a86888985577d73187759f077a'
        '0.2.4-rc1' = '7bf23604e0e8f750657e21f5ce7275e1cb0b6e8f30cd23789d56e6f43c600de0'
        '0.2.5' = 'f8dda5d3b1452993245e3c25d69ffbb21aa7713ac5dd89109ca2ad73a0d444a7'
        '0.2.4' = '0ed3bc928eb34a76c5039f5be26494ead809e96c9d8bc76a844759fe4b82810b'
    }
    foreach ($version in $versions.Keys) {
        $previous = Join-Path $temp ("fixture-" + $version)
        [IO.File]::WriteAllText($previous,"inert old version $version")
        $oldHash = (Get-FileHash -LiteralPath $previous).Hash.ToLowerInvariant()
        $known = $versions[$version]
        if (!$scriptText.Contains($known)) { throw "Missing release hash $version" }
        $runner = [ScriptBlock]::Create($scriptText.Replace($known,$oldHash))
        $backupName = 'switch-vault-backup-' + $oldHash.Substring(0,12) + '.nro'
        $stageName = 'switch-vault-stage-' + $oldHash.Substring(0,12) + '-' + $targetHash.Substring(0,12) + '.nro'
        Reset-VaultTree
        $projectDir.File($mainName,$previous)
        $projectDir.File('config.0','not-source-data')
        Invoke-VaultCase -ReadOnly
        Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and $projectDir.Entries.Count -eq 2) "$version read-only"
        Invoke-VaultCase
        Confirm-VaultCase ((Get-VaultTestSource $backupName) -eq $previous -and
            (Get-VaultTestSource 'config.0') -eq 'not-source-data' -and
            (Get-FileHash -LiteralPath (Get-VaultTestSource)).Hash -eq $targetHash) "$version upgrade and .nro backup"
    }

    Reset-VaultTree -Absent
    Invoke-VaultCase -ReadOnly
    Confirm-VaultCase ($appsDir.Entries.Count -eq 0) 'absent project, no writes'
    Invoke-VaultCase
    $projectDir = $appsDir.Entries[0].GetFolder
    Confirm-VaultCase ($projectDir.Entries.Count -eq 2 -and (Get-VaultTestSource)) 'fresh install and notices'
    Invoke-VaultCase
    Confirm-VaultCase ($projectDir.Entries.Count -eq 2) 'same version is idempotent'
    Reset-VaultTree
    $projectDir.File($mainName,$previous)
    $projectDir.File($stageName,$target)
    Invoke-VaultCase -Only $oldHash
    Confirm-VaultCase ((Get-VaultTestSource) -eq $target -and (Get-VaultTestSource $backupName) -eq $previous) 'resume after stage'
    Reset-VaultTree
    $projectDir.File($backupName,$previous)
    $projectDir.File($stageName,$target)
    Invoke-VaultCase
    Confirm-VaultCase ((Get-VaultTestSource) -eq $target -and (Get-VaultTestSource $backupName) -eq $previous) 'resume after backup rename'
    Reset-VaultTree
    $initial = 'switch-vault-stage-initial-' + $targetHash.Substring(0,12) + '.nro'
    $projectDir.File($initial,$target)
    Invoke-VaultCase
    Confirm-VaultCase ((Get-VaultTestSource) -eq $target) 'resume interrupted first install'
    Reset-VaultTree
    $projectDir.File($mainName,$foreign)
    Invoke-VaultCase -Reject
    Confirm-VaultCase ((Get-VaultTestSource) -eq $foreign -and $projectDir.Entries.Count -eq 1) 'unknown program'
    foreach ($conflict in @($stageName,$backupName,'THIRD_PARTY_NOTICES.txt')) {
        Reset-VaultTree
        $projectDir.File($mainName,$previous)
        $projectDir.File($conflict,$previous)
        Invoke-VaultCase -Reject
        Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and (Get-VaultTestSource $conflict) -eq $previous) "conflict preserved $conflict"
    }
    Reset-VaultTree
    $projectDir.File($mainName,$previous)
    $simulateFailure = $true
    Invoke-VaultCase -Reject
    Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and (Get-VaultTestSource $stageName)) 'activation failure restored old version'
    $simulateFailure = $false
    Invoke-VaultCase
    Confirm-VaultCase ((Get-VaultTestSource) -and (Get-VaultTestSource $backupName) -eq $previous) 'retry after rollback'
    Reset-VaultTree
    $projectDir.File($mainName,$previous)
    Invoke-VaultCase -Reject -Only ('a'*64)
    Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and $projectDir.Entries.Count -eq 1) 'no arbitrary hash override'
    Invoke-VaultCase -Reject -Only $versions['0.1.2']
    Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and $projectDir.Entries.Count -eq 1) 'explicit version mismatch'
    Reset-VaultTree
    $projectDir.File($backupName,$foreign)
    $projectDir.File($stageName,$target)
    Invoke-VaultCase -Reject
    Confirm-VaultCase (!(Get-VaultTestSource) -and $projectDir.Entries.Count -eq 2) 'unverified backup'
    Reset-VaultTree
    $projectDir.File($stageName,$target)
    $projectDir.File($initial,$target)
    $projectDir.File($backupName,$previous)
    Invoke-VaultCase -Reject
    Confirm-VaultCase (!(Get-VaultTestSource) -and $projectDir.Entries.Count -eq 3) 'ambiguous staged copies'
    Reset-VaultTree
    $projectDir.File('Switch-Vault.nro',$previous)
    Invoke-VaultCase -Reject
    Confirm-VaultCase ($projectDir.Entries.Count -eq 1) 'case-insensitive conflict'
    Reset-VaultTree
    $projectDir.File($mainName,$previous)
    [IO.File]::WriteAllText($checksum,('0'*64)+'  switch/switch-vault/switch-vault.nro')
    Invoke-VaultCase -Reject
    Confirm-VaultCase ((Get-VaultTestSource) -eq $previous -and $projectDir.Entries.Count -eq 1) 'package checksum mismatch'
    Write-Output "PASS $passed isolated checks"
} finally {
    $verifiedPath = (Resolve-Path -LiteralPath $temp).ProviderPath
    if ((Split-Path -Parent $verifiedPath).TrimEnd('\') -eq $base.TrimEnd('\') -and
        (Split-Path -Leaf $verifiedPath) -match '^sv-test-[a-f0-9]{32}$' -and
        !(Get-Item -LiteralPath $verifiedPath).LinkType) {
        Remove-Item -LiteralPath $verifiedPath -Recurse -Force
    }
}
