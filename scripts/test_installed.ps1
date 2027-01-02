#Requires -Version 7.3
param(
    [Parameter(Mandatory)][string]$Windhawk,
    [string[]]$Mods,
    [ValidateRange('NonNegative')][int]$WatchSeconds = 0
)

$ErrorActionPreference = 'Stop'
$Windhawk = (Resolve-Path -LiteralPath $Windhawk).Path
$engine = Join-Path $Windhawk 'AppData/Engine'
$compiler = Join-Path $Windhawk 'Compiler/bin/clang++.exe' -Resolve
$statusDir = Join-Path $engine 'ModsWritable/mod-status' -Resolve
$requested = $Mods -split '\s*,\s*' | Where-Object { $_ }
$installed = @{}
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $engine 'Mods') -Filter '*.ini' -File) {
    $config = @{}
    foreach ($line in Get-Content -LiteralPath $file.FullName -Encoding Unicode) {
        if ($line -eq '[Settings]') { break }
        if ($line -match '^(\w+)=(.*)$') { $config[$Matches[1]] = $Matches[2] }
    }
    if ($config.Disabled -eq '0') {
        $id = $file.BaseName -replace '^local@', ''
        $installed[$id] += @([pscustomobject]@{ File = $file; Config = $config })
    }
}
$ids = if ($requested) { $requested -replace '^local@', '' } else { $installed.Keys }
if (!$ids) { throw 'No enabled Windhawk mods found' }

function Invoke-WindhawkTestProcess([string]$Program, [string[]]$Arguments, [string]$Directory, [int]$TimeoutMs) {
    $child = [Diagnostics.Process]::new()
    try {
        $child.StartInfo.FileName = $Program
        $child.StartInfo.WorkingDirectory = $Directory
        $child.StartInfo.UseShellExecute = $false
        $child.StartInfo.CreateNoWindow = $true
        $child.StartInfo.RedirectStandardOutput = $true
        $child.StartInfo.RedirectStandardError = $true
        foreach ($argument in $Arguments) { $child.StartInfo.ArgumentList.Add($argument) }
        [void]$child.Start()
        $stdout = $child.StandardOutput.ReadToEndAsync()
        $stderr = $child.StandardError.ReadToEndAsync()
        if (!$child.WaitForExit($TimeoutMs)) {
            $child.Kill($true)
            $child.WaitForExit()
            return @{ Code = 1; Message = "Timed out after $TimeoutMs ms" }
        }
        return @{ Code = $child.ExitCode; Message = ($stdout.Result + $stderr.Result).Trim() -replace '[\r\n]+', ' ' }
    } finally {
        $child.Dispose()
    }
}

function Get-WindhawkWorkerLibraries {
    $query = @'
$ErrorActionPreference = 'Stop'
$pipe = [IO.Pipes.NamedPipeClientStream]::new('.', 'PIPE_NAME', 'Out', 'None', 'Anonymous')
$pipe.Connect(5000)
$writer = [IO.StreamWriter]::new($pipe)
try {
    $session = [Diagnostics.Process]::GetCurrentProcess().SessionId
    foreach ($process in [Diagnostics.Process]::GetProcessesByName('windhawk')) {
        if ($process.SessionId -ne $session) { continue }
        $instance = [System.Management.ManagementObject]::new(('Win32_Process.Handle=''{0}''' -f $process.Id))
        if ($instance['CommandLine'] -notmatch '\s-tool-mod\s+\x22(local@[a-z0-9-]+)\x22\s*$') { continue }
        $worker = $Matches[1]
        foreach ($module in $process.Modules) {
            if ($module.ModuleName -like ($worker + '_*.dll')) {
                $writer.WriteLine(('{0}_{1}_{2}|{3}' -f $process.Id, $process.StartTime.ToFileTimeUtc(), $worker, $module.ModuleName))
            }
        }
    }
} finally {
    $writer.Dispose()
}
'@
    $pipeName = [guid]::NewGuid().ToString('N')
    $options = [IO.Pipes.PipeOptions]::Asynchronous -bor [IO.Pipes.PipeOptions]::CurrentUserOnly
    $pipe = [IO.Pipes.NamedPipeServerStream]::new($pipeName, 'In', 1, 'Byte', $options)
    try {
        $connection = $pipe.WaitForConnectionAsync()
        $system = [Environment]::GetFolderPath('SystemX86')
        $powershell = Join-Path $system 'WindowsPowerShell/v1.0/powershell.exe'
        $arguments = '-NoProfile -NonInteractive -Command "' + $query.Replace('PIPE_NAME', $pipeName) + '"'
        $reader = Start-Process -FilePath $powershell -ArgumentList $arguments -WorkingDirectory $system -Verb RunAs -WindowStyle Hidden -PassThru
        try {
            if (!$connection.Wait(10000)) { throw 'Windhawk module query did not connect' }
            $data = [IO.StreamReader]::new($pipe).ReadToEndAsync()
            if (!$reader.WaitForExit(10000) -or $reader.ExitCode -or !$data.Wait(5000)) {
                throw 'Could not read the local modules of elevated Windhawk hosts'
            }
        } finally {
            $reader.Dispose()
        }
    } finally {
        $pipe.Dispose()
    }
    $libraries = @{}
    foreach ($line in $data.Result -split '\r?\n') {
        if (!$line) { continue }
        $identity, $name = $line -split '\|', 2
        $libraries[$identity] += @($name)
    }
    return $libraries
}

$probes = @{
    test_mod_behavior = @(
        'disable-feedback-hub-hotkey', 'disable-office-hotkeys', 'dot-hide',
        'explorer-details-better-file-sizes', 'modernize-folder-picker-dialog',
        'no-flash-window', 'remove-ms-store-open-with', 'slick-window-arrangement'
    )
    test_shell_layout = @(
        'file-explorer-remove-suffixes', 'start-menu-all-apps', 'start-menu-open-location',
        'system-tray-folders', 'system-tray-icon-order', 'taskbar-start-button-position',
        'taskbar-tray-system-icon-tweaks', 'windows-11-taskbar-styler'
    )
    test_taskbar_clicks = @('pinned-items-double-click', 'taskbar-button-click')
    test_utility_mods = @(
        'auto-maximize', 'capslock-indicator', 'desktop-media', 'explorer-tab-utility', 'superf4'
    )
    test_window_behavior = @(
        'ignore-focus-loss', 'notifications-placement', 'taskbar-thumbnails', 'win-d-per-monitor'
    )
}
$results = @{ Passed = 0; Failed = 0; Inconclusive = 0 }
$work = [IO.Directory]::CreateTempSubdirectory('windhawk-tests-')
try {
    $tests = @{}
    foreach ($probe in $probes.Keys) {
        $targets = $probes[$probe] | Where-Object { $_ -in $ids }
        if (!$targets) { continue }
        $exe = Join-Path $work.FullName "$probe.exe"
        $build = Invoke-WindhawkTestProcess $compiler @(
            '-target', 'x86_64-w64-mingw32', '-std=c++23', '-O2', '-static', '-municode',
            '-DWINVER=0x0A00', '-D_WIN32_WINNT=0x0A00', '-DUNICODE', '-D_UNICODE',
            '-I', (Join-Path $Windhawk 'AppData/ModsSource'),
            (Join-Path $PSScriptRoot "$probe.cpp"), '-o', $exe, '-lole32', '-loleaut32',
            '-luuid', '-luiautomationcore', '-ldwmapi', '-lshell32', '-lpropsys',
            '-lversion', '-lcomctl32', '-lruntimeobject', '-lshcore',
            '-lgdi32', '-loleacc', '-lshlwapi', '-ladvapi32'
        ) $work.FullName 90000
        if ($build.Code) { Write-Warning "Could not build $probe. $($build.Message)" }
        foreach ($id in $targets) {
            $tests[$id] = if (!$build.Code) { $exe }
        }
    }

    $session = (Get-Process -Id $PID).SessionId
    $processes = @{}
    $shell = @{}
    $loaded = @{}
    $running = Get-Process | Where-Object SessionId -eq $session
    foreach ($process in $running) {
        $name = $process.ProcessName + '.exe'
        $processes[$process.Id] = $process
        if ($name -in 'explorer.exe', 'StartMenuExperienceHost.exe') {
            $shell[$name] += @($process)
        }
    }
    $managers = $running | Where-Object ProcessName -eq 'windhawk'
    if (!$managers) { throw 'Windhawk is not running in this session' }
    foreach ($process in $managers) {
        $prefix = "$($process.Id)_$($process.StartTime.ToFileTimeUtc())_"
        foreach ($path in [IO.Directory]::EnumerateFiles($statusDir, "$prefix*")) {
            $target, $mod = [IO.Path]::GetFileName($path).Substring($prefix.Length) -split '_', 2
            if (!$processes.ContainsKey([int]$target) -or ($mod -replace '^local@', '') -notin $ids) { continue }
            try {
                $stream = [IO.File]::Open($path, 'Open', 'Read', [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
            } catch [IO.FileNotFoundException] {
                continue
            }
            $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::Unicode)
            try {
                $hostName, $state = $reader.ReadToEnd() -split '\|', 2
            } finally {
                $reader.Dispose()
            }
            if ($state -eq 'Loaded' -and ($processes[[int]$target].ProcessName + '.exe') -eq $hostName) {
                $loaded[$mod] += @([int]$target)
            }
        }
    }

    $workerLibraries = $null
    $report = foreach ($id in $ids | Sort-Object -Unique) {
        $row = [pscustomobject]@{
            Id = $id; Mod = $id; Loaded = 0; Result = 'Failed'; Detail = 'No enabled copy'
            Probe = $null; Config = $null
        }
        $row
        $copies = $installed[$id]
        if (!$copies) { continue }
        if ($copies.Count -gt 1) {
            $row.Detail = 'Remote and local copies are both enabled'
            continue
        }
        $config = $copies[0].Config
        $row.Config = $copies[0].File.FullName
        $row.Mod = $copies[0].File.BaseName
        $live = $loaded[$row.Mod]
        $row.Loaded = $live.Count
        if ("local@$id" -in $requested -and $row.Mod -ne "local@$id") {
            $row.Detail = 'Only the remote copy is enabled'
            continue
        }
        if ($row.Mod -eq "local@$id" -and $loaded[$id]) {
            $row.Detail = 'Remote copy is still loaded'
            continue
        }
        if (!$config.LibraryFileName -or !(Test-Path -LiteralPath (Join-Path $engine "Mods/64/$($config.LibraryFileName)"))) {
            $row.Detail = 'Configured 64-bit DLL missing'
            continue
        }
        if ($tests.ContainsKey($id) -and !$tests[$id]) {
            $row.Detail = 'Behavior test did not compile'
            continue
        }
        $include = $config.IncludeCustom -split '\|'
        $exclude = $config.ExcludeCustom -split '\|'
        if ($config.IncludeExcludeCustomOnly -ne '1') {
            $include += $config.Include -split '\|'
            $exclude += $config.Exclude -split '\|'
        }
        $row.Result = 'Inconclusive'
        $row.Detail = if ($row.Loaded) { 'No automated behavior check' } else { 'No live loaded target' }
        if ($row.Loaded) { $row.Probe = $tests[$id] }
        $worker = $id -in $probes.test_utility_mods -and $id -ne 'explorer-tab-utility' -and $row.Mod.StartsWith('local@')
        if ($worker -or ($row.Loaded -and ($id -eq 'ignore-focus-loss' -or 'windhawk.exe' -in $include))) {
            $matched = $false
            foreach ($target in $live) {
                $process = $processes[$target]
                if ($worker) {
                    if ($process.ProcessName -ne 'windhawk') { continue }
                    if ($null -eq $workerLibraries) { $workerLibraries = Get-WindhawkWorkerLibraries }
                    $libraries = $workerLibraries["$($process.Id)_$($process.StartTime.ToFileTimeUtc())_$($row.Mod)"]
                } else {
                    $libraries = $process.Modules.ModuleName
                }
                if ($config.LibraryFileName -in $libraries) {
                    $matched = $true
                    break
                }
            }
            if (!$matched) {
                $row.Result = 'Failed'
                $row.Detail = if ($worker) { 'No matching live status and DLL in the dedicated Windhawk worker' } else { 'Configured DLL not found in a matching live target' }
                $row.Probe = $null
                continue
            }
        }
        foreach ($name in 'explorer.exe', 'StartMenuExperienceHost.exe') {
            if ($name -notin $include -and '*' -notin $include) { continue }
            if ($name -in $exclude) { continue }
            if (!$shell[$name]) {
                $row.Detail = "$name is not running"
                $row.Probe = $null
                break
            }
            $matching = $shell[$name] | Where-Object {
                $_.Id -in $live -and $config.LibraryFileName -in $_.Modules.ModuleName
            }
            if (!$matching) {
                $row.Result = 'Failed'
                $row.Detail = "No matching live status and DLL in $name"
                $row.Probe = $null
                break
            }
        }
    }

    $pending = @($report | Where-Object Probe)
    $watch = $null
    while ($pending.Count) {
        if ($watch) {
            if ($watch.Elapsed.TotalSeconds -ge $WatchSeconds) { break }
            Start-Sleep -Milliseconds 200
            $current = [WindhawkTests.Foreground]::GetForegroundWindow()
            if (!$current -or $current -eq $last) { continue }
            $last = $current
            Start-Sleep -Milliseconds 300
        }
        foreach ($row in $pending) {
            $timeout = 20000
            if ($watch) {
                $remaining = $WatchSeconds * 1000L - $watch.ElapsedMilliseconds
                if ($remaining -lt 1000) { break }
                $timeout = [Math]::Min(20000L, $remaining)
            }
            $fixture = $work.CreateSubdirectory($row.Id)
            $test = Invoke-WindhawkTestProcess $row.Probe @($row.Config) $fixture.FullName $timeout
            $row.Result = switch ($test.Code) { 0 { 'Passed' } 2 { 'Inconclusive' } default { 'Failed' } }
            $row.Detail = if ($test.Message) { $test.Message } else { "Probe exit $($test.Code)" }
        }
        if (!$WatchSeconds) { break }
        $pending = @($pending | Where-Object {
            $_.Result -eq 'Inconclusive' -and $_.Id -in $probes.test_shell_layout
        })
        if ($pending.Count -and !$watch) {
            Add-Type -Namespace WindhawkTests -Name Foreground -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("user32.dll")]
public static extern System.IntPtr GetForegroundWindow();
'@
            $last = [WindhawkTests.Foreground]::GetForegroundWindow()
            $watch = [Diagnostics.Stopwatch]::StartNew()
            Write-Output "Watching for foreground changes for up to $WatchSeconds seconds"
        }
    }
    foreach ($row in $report) {
        $results[$row.Result]++
        Write-Output "$($row.Result)  $($row.Mod)  Loaded in $($row.Loaded)  $($row.Detail)"
    }
} finally {
    if ([IO.Path]::GetRelativePath([IO.Path]::GetTempPath(), $work.FullName) -eq $work.Name) {
        Remove-Item -LiteralPath $work.FullName -Recurse -Force
    }
}

Write-Output "$($results.Passed) passed, $($results.Failed) failed, $($results.Inconclusive) inconclusive"
if ($results.Failed) { exit 1 }
if ($results.Inconclusive) { exit 2 }
exit 0
