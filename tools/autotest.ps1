#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)]
    [ValidateSet('arm', 'disarm', 'status', 'run', 'report')]
    [string] $Action,
    [ValidateSet('prepare', 'game', 'coc')]
    [string] $Mode = 'game',
    [string] $Save,
    [string] $OutSave,
    [string] $MO2 = 'G:\TAKEALOOK\ModOrganizer.exe',
    [string] $Profile = 'TKL - MUNG ADDON - SPS Test',
    [string] $Saves,
    [string] $Store,
    [string] $SKSE,
    [string] $RecorderDll = 'G:\skyrim-build\TulliusNovelist\package\recorder\SKSE\Plugins\TulliusNovelist.dll',
    [string] $RootBuilderLog,
    [ValidateRange(1, 120)]
    [int] $StepTimeoutSeconds,
    [datetimeoffset] $ProcessStart,
    [datetimeoffset] $ProcessEnd,
    [ValidateRange(1, [int]::MaxValue)]
    [int] $GamePid,
    [guid] $RunId,
    [switch] $DryRun
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$invariant = [Globalization.CultureInfo]::InvariantCulture
$documents = [Environment]::GetFolderPath('MyDocuments')
$skyrimDocuments = Join-Path $documents 'My Games\Skyrim Special Edition'
$defaultStore = Join-Path $skyrimDocuments 'TulliusNovelist'
if (!$PSBoundParameters.ContainsKey('Store')) { $Store = $defaultStore }
if (!$SKSE) { $SKSE = Join-Path $skyrimDocuments 'SKSE' }
$mo2Dir = Split-Path -Parent ([IO.Path]::GetFullPath($MO2))
$profilePath = Join-Path $mo2Dir "profiles\$Profile"
$markerName = 'TulliusNovelistAutoTest.marker'
$marker = Join-Path $SKSE $markerName
$stageLog = Join-Path $SKSE 'TulliusNovelistAutoTest.log'
$cleanupReceipt = Join-Path $SKSE 'TulliusNovelistAutoTest.cleanup.json'
$baseSave = 'TN_autotest_base'
$esp = 'TulliusNovelistTest.esp'

function Require-Path([string] $Path, [string] $What, [string] $Type = 'Leaf') {
    if (!(Test-Path -LiteralPath $Path -PathType $Type)) {
        throw "$What 경로를 찾을 수 없습니다 — $Path"
    }
}

function Test-SameDirectory([string] $First, [string] $Second) {
    return [StringComparer]::OrdinalIgnoreCase.Equals(
        [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($First)),
        [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Second)))
}

function Resolve-SaveDirectory {
    if (!$Profile -or $Profile -in '.', '..' -or $Profile.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) {
        throw "유효한 MO2 프로필 이름이 필요합니다 — $Profile"
    }
    $settings = Join-Path $profilePath 'settings.ini'
    $inGeneral = $localSaves = $false
    if (Test-Path -LiteralPath $settings -PathType Leaf) {
        foreach ($line in Get-Content -LiteralPath $settings -Encoding utf8) {
            if ($line -match '^\s*\[(.*?)\]\s*$') {
                $inGeneral = $Matches[1] -eq 'General'
            } elseif ($inGeneral -and $line -match '^\s*LocalSaves\s*=\s*(.*?)\s*$') {
                $localSaves = $Matches[1] -eq 'true'
            }
        }
    }
    if ($localSaves) { return Join-Path $profilePath 'saves' }
    return Join-Path $skyrimDocuments 'Saves'
}

function Normalize-Slot([string] $Name) {
    $name = $Name -ireplace '\.ess$', ''
    if (!$name -or $name -ne $name.Trim() -or $name.EndsWith('.') -or
        $name -match '[<>:"/\\|?*\x00-\x1F\x7F]' -or
        $name -match '^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:\.|$)' -or
        [Text.Encoding]::UTF8.GetByteCount($name) -ge 256) {
        throw "유효한 세이브 슬롯 이름이 필요합니다 — $Name"
    }
    return $name
}

function Get-SaveFiles {
    Get-ChildItem -LiteralPath $Saves -File -Force | Where-Object { $_.Extension -in '.ess', '.skse' }
}

function Get-SaveSnapshot {
    $snapshot = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in Get-SaveFiles) {
        $snapshot.Add($file.Name, @($file.Length, $file.LastWriteTimeUtc.Ticks))
    }
    return ,$snapshot
}

function Get-GameProcesses {
    Get-Process -Name SkyrimSE, skse64_loader -ErrorAction SilentlyContinue
}

function Resolve-Slots([string] $Id) {
    $inputSlot = ''
    $outputSlot = ''
    switch ($Mode) {
        'prepare' {
            $inputSlot = Normalize-Slot $Save
            if ($OutSave -and (Normalize-Slot $OutSave) -ine $baseSave) {
                throw "prepare 출력 슬롯은 $baseSave 입니다"
            }
            $outputSlot = $baseSave
        }
        'game' {
            if ($Save -and (Normalize-Slot $Save) -ine $baseSave) {
                throw "game 입력 슬롯은 $baseSave 입니다"
            }
            $inputSlot = $baseSave
            $outputSlot = if ($OutSave) { Normalize-Slot $OutSave } else { "TN_autotest_${Id}" }
            if ($outputSlot -ieq $baseSave) { throw "game 출력이 기준 세이브와 충돌합니다 — $outputSlot" }
        }
        'coc' {
            if ($Save -or $OutSave) { throw 'coc 모드에서는 세이브 슬롯을 지정할 수 없습니다' }
        }
    }
    if ($inputSlot -and $inputSlot -ieq $outputSlot) {
        throw "입력과 출력 세이브가 충돌합니다 — $inputSlot"
    }
    return @{ Input = $inputSlot; Output = $outputSlot }
}

function Find-ModFile([string[]] $Mods, [string] $RelativePath) {
    $copies = @(
        foreach ($mod in $Mods) {
            $path = Join-Path $mo2Dir "mods\$mod\$RelativePath"
            if (Test-Path -LiteralPath $path -PathType Leaf) { Get-Item -LiteralPath $path }
        }
    )
    if ($copies.Count -ne 1) {
        throw "활성 MO2 모드에서 $RelativePath 파일이 한 개 필요합니다. 발견 $($copies.Count)개"
    }
    return $copies[0]
}

# MO2 lists every plugin in loadorder.txt, and in plugins.txt the inactive ones without a leading *.
# SKSE writes the plugins a save was made with at the start of its .skse file.
function Get-MissingPlugins([string] $CoSave, [string[]] $PluginLines) {
    $loadOrder = Get-Content -LiteralPath (Join-Path $profilePath 'loadorder.txt') -Encoding utf8
    $loaded = [Collections.Generic.HashSet[string]]::new([string[]] $loadOrder, [StringComparer]::OrdinalIgnoreCase)
    $loaded.ExceptWith([string[]] @($PluginLines | Where-Object { !$_.StartsWith('*') }))
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($CoSave))
    try {
        $null = $reader.ReadBytes(32)
        if ([Text.Encoding]::ASCII.GetString($reader.ReadBytes(4)) -cne 'NGLP') {
            throw "플러그인 목록이 없는 파일입니다 — $CoSave"
        }
        $null = $reader.ReadBytes(8)
        for ($count = $reader.ReadUInt16(); $count -gt 0; --$count) {
            if ($reader.ReadByte() -eq 0xFE) { $null = $reader.ReadUInt16() }
            $name = [Text.Encoding]::UTF8.GetString($reader.ReadBytes($reader.ReadUInt16()))
            if (!$loaded.Contains($name)) { $name }
        }
    } finally { $reader.Dispose() }
}

function Get-RootLogs {
    if ($RootBuilderLog) {
        Get-Item -LiteralPath $RootBuilderLog -ErrorAction SilentlyContinue
    } else {
        Get-ChildItem -LiteralPath (Join-Path $mo2Dir 'logs') -Filter '*.log' -File -ErrorAction SilentlyContinue
    }
}

function Get-LogOffsets {
    $offsets = @{}
    foreach ($log in Get-RootLogs) {
        $offsets[$log.FullName] = @{
            Length = $log.Length
            Creation = $log.CreationTimeUtc.Ticks
        }
    }
    return $offsets
}

function Test-RootBuilderClear([hashtable] $Receipt) {
    if (!$Receipt.ExitedTicks) { return $false }
    foreach ($log in Get-RootLogs) {
        if ($log.LastWriteTimeUtc.Ticks -lt $Receipt.ExitedTicks) { continue }
        $previous = $Receipt.Offsets[$log.FullName]
        $offset = 0L
        if ($previous -and $previous.Creation -eq $log.CreationTimeUtc.Ticks -and $previous.Length -le $log.Length) {
            $offset = [long] $previous.Length
        }
        try {
            $stream = [IO.File]::Open($log.FullName, 'Open', 'Read', 'ReadWrite, Delete')
            try {
                $stream.Position = $offset
                $reader = [IO.StreamReader]::new($stream)
                try {
                    while ($null -ne ($line = $reader.ReadLine())) {
                        if (!$line.Contains('Clear complete!', [StringComparison]::Ordinal) -or
                            $line -notmatch '^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\s+\w+\]') { continue }
                        $clearedAt = [datetime]::MinValue
                        if ([datetime]::TryParseExact($Matches[1], 'yyyy-MM-dd HH:mm:ss.fff', $invariant,
                                [Globalization.DateTimeStyles] 'AssumeUniversal, AdjustToUniversal', [ref] $clearedAt) -and
                            $clearedAt.Ticks -gt $Receipt.ExitedTicks) { return $true }
                    }
                } finally { $reader.Dispose() }
            } finally { $stream.Dispose() }
        } catch [IO.IOException] {
            # MO2 may be replacing or rotating a log. Try again on the next poll.
        }
    }
    return $false
}

function Assert-PreviousCleanup {
    if (!(Test-Path -LiteralPath $cleanupReceipt -PathType Leaf)) { return }
    $receipt = Get-Content -LiteralPath $cleanupReceipt -Raw | ConvertFrom-Json -AsHashtable
    if (!(Test-RootBuilderClear $receipt)) {
        throw "이전 시험 PID $($receipt.Pid)의 RootBuilder Clear complete!를 확인해야 합니다 — $cleanupReceipt"
    }
}

function Assert-Preflight([hashtable] $Slots) {
    Require-Path $MO2 'MO2 실행 파일'
    Require-Path $Saves '시험 세이브 폴더' Container
    Require-Path $SKSE 'SKSE 폴더' Container
    Require-Path $RecorderDll '비교할 기록기 빌드 DLL'
    Get-Command python -CommandType Application -ErrorAction Stop | Out-Null
    $ini = Join-Path $mo2Dir 'ModOrganizer.ini'
    Require-Path $ini 'MO2 설정'
    $selected = @(
        Get-Content -LiteralPath $ini -Encoding utf8 | ForEach-Object {
            if ($_ -match '^\s*selected_profile\s*=\s*(.*?)\s*$') { $Matches[1] }
        }
    )
    if ($selected.Count -ne 1 -or
        ($selected[0].Trim('"') -creplace '^@ByteArray\((.*)\)$', '$1') -cne $Profile) {
        throw "MO2 선택 프로필이 시험 프로필과 다릅니다 — $Profile"
    }
    $modlist = Join-Path $profilePath 'modlist.txt'
    $plugins = Join-Path $profilePath 'plugins.txt'
    Require-Path $modlist '프로필 모드 목록'
    Require-Path $plugins '프로필 플러그인 목록'
    $enabled = @(Get-Content -LiteralPath $modlist -Encoding utf8 | ForEach-Object {
        if ($_.StartsWith('+')) { $_.Substring(1) }
    })
    $activePlugins = @(Get-Content -LiteralPath $plugins -Encoding utf8 | ForEach-Object { $_.Trim() })
    if ($activePlugins -inotcontains "*$esp") { throw "시험 ESP가 활성 상태가 아닙니다 — $esp" }
    $installed = Find-ModFile $enabled 'SKSE\Plugins\TulliusNovelist.dll'
    foreach ($asset in @($esp, 'SKSE\Plugins\TulliusNovelistAutoTest.dll',
            'Scripts\TNTestSenderEffectScript.pex', 'Scripts\TNAutoTest.pex')) {
        Find-ModFile $enabled $asset | Out-Null
    }
    if ((Get-FileHash -LiteralPath $installed.FullName -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $RecorderDll -Algorithm SHA256).Hash) {
        throw '설치한 기록기 DLL SHA256이 빌드 산출물과 다릅니다'
    }
    if (@(Get-GameProcesses).Count) { throw 'SkyrimSE 또는 SKSE 로더가 이미 실행 중입니다' }
    if (Test-Path -LiteralPath $marker) { throw "이미 표식이 있습니다 — $marker" }
    Assert-PreviousCleanup
    $files = @(Get-SaveFiles)
    if ($Slots.Output -and @($files | Where-Object { $_.BaseName -ieq $Slots.Output }).Count) {
        throw "출력 슬롯이 이미 존재합니다 — $($Slots.Output)"
    }
    $inputFile = $null
    if ($Slots.Input) {
        $inputs = @($files | Where-Object { $_.BaseName -ieq $Slots.Input -and $_.Extension -ieq '.ess' })
        if ($inputs.Count -ne 1) { throw "입력 세이브를 찾을 수 없습니다 — $($Slots.Input).ess" }
        $inputFile = $inputs[0].FullName
        $Slots.Input = $inputs[0].BaseName
        # The DLL loads the save even without these plugins, so name them here.
        try {
            $missing = @(Get-MissingPlugins ([IO.Path]::ChangeExtension($inputFile, '.skse')) $activePlugins)
            if ($missing.Count) {
                Write-Host "주의 · 입력 세이브에 있던 플러그인 $($missing.Count)개가 지금 켜져 있지 않아 빠진 채로 불러옵니다 — $($missing -join ', ')"
            }
        } catch {
            Write-Host "주의 · 입력 세이브의 플러그인을 대조하지 못했습니다 — $($_.Exception.Message)"
        }
    }
    return $inputFile
}

function Write-Marker([string] $Id, [hashtable] $Slots) {
    $now = [datetime]::UtcNow
    $created = $now.ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", $invariant)
    $expires = $now.AddMinutes(15).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", $invariant)
    $fields = @("run_id=$Id", "mode=$($Mode.ToLowerInvariant())", "save=$($Slots.Input)",
        "out_save=$($Slots.Output)", "created=$created", "expires=$expires")
    if ($StepTimeoutSeconds) { $fields += "timeout_seconds=$StepTimeoutSeconds" }
    $temp = "$marker.$Id.tmp"
    try {
        [IO.File]::WriteAllLines($temp, $fields, [Text.UTF8Encoding]::new($false))
        [IO.File]::Move($temp, $marker)
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }
    }
}

function Get-MarkerFiles([string] $OnlyId) {
    if (!(Test-Path -LiteralPath $SKSE -PathType Container)) { return }
    # Probe the source before the claims so the DLL's rename is covered by both queries.
    $files = @(
        Get-ChildItem -LiteralPath $SKSE -Filter $markerName -File -Force | Where-Object Name -eq $markerName
        Get-ChildItem -LiteralPath $SKSE -Filter "$markerName.claimed-*" -File -Force |
            Where-Object { $_.BaseName -eq $markerName -and $_.Extension -match '^\.claimed-\d+$' }
    )
    foreach ($file in $files) {
        if (!$OnlyId -or @(Get-Content -LiteralPath $file.FullName -Encoding utf8) -ccontains "run_id=$OnlyId") {
            $file
        }
    }
}

function Clear-Marker([string] $OnlyId) {
    for ($attempt = 0; $attempt -lt 2; ++$attempt) {
        try {
            foreach ($file in Get-MarkerFiles $OnlyId) {
                try {
                    Remove-Item -LiteralPath $file.FullName -Force
                    $file.FullName
                } catch {
                    # Check what remains, including a marker the DLL claimed during removal.
                }
            }
            $remaining = @(Get-MarkerFiles $OnlyId)
            if (!$remaining.Count) { return }
            $failure = $remaining.FullName -join ', '
        } catch {
            $failure = $_.Exception.Message
        }
    }
    throw "시험 표식 회수 실패 — $failure"
}

function Assert-SavesIntact($Before, [string] $InputFile, [string] $InputHash, [string] $OutputSlot) {
    $after = Get-SaveSnapshot
    $changed = @(
        foreach ($name in (@($Before.Keys) + @($after.Keys) | Sort-Object -Unique)) {
            if ($OutputSlot -and [IO.Path]::GetFileNameWithoutExtension($name) -ieq $OutputSlot) { continue }
            if (!$Before.ContainsKey($name) -or !$after.ContainsKey($name) -or
                $Before[$name][0] -ne $after[$name][0] -or $Before[$name][1] -ne $after[$name][1]) {
                $name
            }
        }
    )
    if ($changed.Count) { throw "허용 범위 밖의 세이브가 변경되었습니다 — $($changed -join ', ')" }
    if ($InputFile -and (Get-FileHash -LiteralPath $InputFile -Algorithm SHA256).Hash -ne $InputHash) {
        throw '입력 세이브의 SHA256이 달라졌습니다'
    }
}

function Invoke-Report([datetimeoffset] $Started, [datetimeoffset] $Ended, [int] $PidValue, [string] $Id) {
    $arguments = @('-X', 'utf8', (Join-Path $PSScriptRoot 'report_stage12a.py'), $Store,
        '--autotest', $stageLog, '--mode', $Mode.ToLowerInvariant(), '--saves', $Saves,
        '--process-start', $Started.ToUniversalTime().ToString('o', $invariant),
        '--process-end', $Ended.ToUniversalTime().ToString('o', $invariant))
    if ($PidValue) { $arguments += @('--pid', $PidValue) }
    if ($Id) { $arguments += @('--run-id', $Id) }
    & python @arguments
    return
}

function Write-CleanupReceipt([hashtable] $Receipt) {
    $temp = "$cleanupReceipt.$([guid]::NewGuid().ToString('N')).tmp"
    try {
        $Receipt | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $temp -Encoding utf8
        [IO.File]::Move($temp, $cleanupReceipt, $true)
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }
    }
}

function Invoke-Game([string] $Id, [hashtable] $Slots, [string] $InputFile, $Before, [string] $InputHash) {
    Write-Marker $Id $Slots
    try {
        $launch = [datetime]::UtcNow
        Start-Process -FilePath $MO2 -WorkingDirectory $mo2Dir -ArgumentList '"moshortcut://:SKSE"'
        $spawn = [Diagnostics.Stopwatch]::StartNew()
        $game = $null
        while ($spawn.Elapsed.TotalSeconds -lt 180 -and !$game) {
            $games = @(Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue |
                Where-Object { $_.StartTime.ToUniversalTime() -ge $launch })
            if ($games.Count -gt 1) { throw '동시에 여러 SkyrimSE PID가 나타났습니다' }
            if ($games.Count) { $game = $games[0] } else { Start-Sleep -Milliseconds 250 }
        }
        if (!$game) { throw '180초 안에 새 SkyrimSE PID가 나타나지 않았습니다' }
        # Opening the handle now keeps ExitTime and ExitCode readable after the process exits.
        $null = $game.Handle
        $started = $game.StartTime.ToUniversalTime()
        $receipt = @{ Pid = $game.Id; ExitedTicks = $null; Offsets = (Get-LogOffsets) }
        Write-CleanupReceipt $receipt
        Write-Host "시험 PID $($game.Id) · run_id $Id · $Mode"
        $limit = if ($Mode -eq 'game') { 900 } else { 300 }
        $elapsed = [Diagnostics.Stopwatch]::StartNew()
        while (!$game.WaitForExit(250)) {
            if ($elapsed.Elapsed.TotalSeconds -ge $limit) {
                Assert-SavesIntact $Before $InputFile $InputHash $Slots.Output
                throw "시험 PID $($game.Id)가 제한 시간 ${limit}초 안에 끝나지 않았습니다"
            }
        }
        $ended = $game.ExitTime.ToUniversalTime()
        $receipt.ExitedTicks = $ended.Ticks
        Write-CleanupReceipt $receipt

        $cleanupWait = [Diagnostics.Stopwatch]::StartNew()
        while (!(Test-RootBuilderClear $receipt) -and $cleanupWait.Elapsed.TotalSeconds -lt 60) {
            Start-Sleep -Milliseconds 250
        }
        $cleared = Test-RootBuilderClear $receipt
        if ($cleared) { Remove-Item -LiteralPath $cleanupReceipt -Force }
        Assert-SavesIntact $Before $InputFile $InputHash $Slots.Output
        Invoke-Report $started $ended $game.Id $Id
        $reportCode = $LASTEXITCODE
        if (!$cleared) { throw "PID $($game.Id) 종료 뒤 RootBuilder Clear complete!를 확인하지 못했습니다" }
        if ($game.ExitCode -ne 0) { throw "SkyrimSE PID $($game.Id) 종료 코드 $($game.ExitCode)" }
        return $reportCode
    } finally {
        Clear-Marker $Id | Out-Null
    }
}

try {
    if (!$Store -or !(Test-SameDirectory $Store $defaultStore)) {
        throw "-Store는 시험 DLL이 감시하는 기본 경로와 같아야 합니다 — $defaultStore"
    }
    $savesSpecified = $PSBoundParameters.ContainsKey('Saves')
    if ($savesSpecified -or $Action -in 'run', 'arm', 'report') {
        $profileSaves = Resolve-SaveDirectory
        if ($savesSpecified -and (!$Saves -or !(Test-SameDirectory $Saves $profileSaves))) {
            throw "-Saves는 MO2 프로필의 세이브 경로와 같아야 합니다 — $profileSaves"
        }
        $Saves = $profileSaves
    }
    switch ($Action) {
        'status' {
            $files = @(Get-MarkerFiles)
            if (!$files.Count) { Write-Host '표식 없음' }
            foreach ($file in $files) {
                Write-Host $file.FullName
                Get-Content -LiteralPath $file.FullName -Encoding utf8
            }
            if (Test-Path -LiteralPath $cleanupReceipt) { Write-Host "RootBuilder 정리 확인 파일 — $cleanupReceipt" }
        }
        'disarm' {
            if ($DryRun) {
                Write-Host 'DryRun — 표식 제거 요청 확인'
            } else {
                $removed = $false
                Clear-Marker '' | ForEach-Object {
                    $removed = $true
                    Write-Host "시험 표식을 회수했습니다 — $_"
                }
                if (!$removed) { Write-Host '회수한 표식 없음' }
            }
        }
        'report' {
            if (!$PSBoundParameters.ContainsKey('ProcessStart') -or !$PSBoundParameters.ContainsKey('ProcessEnd')) {
                throw 'report에는 -ProcessStart와 -ProcessEnd가 필요합니다'
            }
            $id = if ($RunId -ne [guid]::Empty) { $RunId.ToString('N') } else { '' }
            Invoke-Report $ProcessStart $ProcessEnd $GamePid $id
            exit $LASTEXITCODE
        }
        default {
            $normalizedDir = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($SKSE)).ToUpperInvariant()
            $digest = [Security.Cryptography.SHA256]::Create()
            try {
                $dirHash = [BitConverter]::ToString($digest.ComputeHash([Text.Encoding]::UTF8.GetBytes($normalizedDir))).Replace('-', '')
            } finally { $digest.Dispose() }
            $gate = [Threading.Mutex]::new($false, "Local\TulliusNovelistAutoTest_${dirHash}")
            $entered = $false
            try {
                try { $entered = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $entered = $true }
                if (!$entered) { throw '이 SKSE 폴더에서 다른 자동 시험 명령이 실행 중입니다' }
                $id = [guid]::NewGuid().ToString('N')
                $slots = Resolve-Slots $id
                $inputPath = Assert-Preflight $slots
                $before = Get-SaveSnapshot
                $inputHash = if ($inputPath) { (Get-FileHash -LiteralPath $inputPath -Algorithm SHA256).Hash } else { '' }
                if ($DryRun) {
                    Write-Host "DryRun 사전 검사 통과 · $Mode · 입력 '$($slots.Input)' · 출력 '$($slots.Output)' · 세이브 $($before.Count)개"
                } elseif ($Action -eq 'arm') {
                    Write-Marker $id $slots
                    Write-Host "시험 표식을 준비했습니다 · $Mode · run_id $id"
                } else {
                    # Send the report to the console while returning only the final status from Invoke-Game.
                    Invoke-Game $id $slots $inputPath $before $inputHash | ForEach-Object {
                        if ($_ -is [int]) { $script:resultCode = $_ } else { Write-Host $_ }
                    }
                    exit $resultCode
                }
            } finally {
                if ($entered) { $gate.ReleaseMutex() }
                $gate.Dispose()
            }
        }
    }
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
