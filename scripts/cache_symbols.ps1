param(
    [Parameter(Mandatory)][string]$Windhawk,
    [Parameter(Mandatory)][string]$Stage,
    [Parameter(Mandatory)][string[]]$Mods
)

$ErrorActionPreference = 'Stop'
$writable = Join-Path $Windhawk 'AppData/Engine/ModsWritable'
$modules = @{}
$hostsToCheck = 'explorer', 'StartMenuExperienceHost'
$processes = Get-Process -Name $hostsToCheck -ErrorAction SilentlyContinue
foreach ($name in $hostsToCheck) {
    if ($name -notin $processes.ProcessName) { Write-Warning "$name is unavailable for symbol lookup" }
}
foreach ($process in $processes) {
    foreach ($module in $process.Modules) {
        $modules[$module.ModuleName] = $module.FileName
    }
}

foreach ($id in $Mods) {
    $config = Join-Path $writable "local@$id.ini"
    if (!(Test-Path -LiteralPath $config)) {
        $config = Join-Path $writable "$id.ini"
    }
    if (!(Test-Path -LiteralPath $config)) { continue }

    $cache = Get-Content -LiteralPath $config -Encoding Unicode
    $names = @{}
    $errors = @{}
    foreach ($line in $cache) {
        if ($line -match '^pdb_\w+=1#([^#]+)#') { $names[$Matches[1]] = $true }
        if ($line -match '^(pdb_[a-f0-9]+)=error:') { $errors[$Matches[1]] = $true }
    }
    $symbols = @{}
    foreach ($name in $modules.Keys) {
        if (!$names[$name] -and !$errors.Count) { continue }
        $image = [System.Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($modules[$name]))
        try {
            $keys = foreach ($entry in $image.ReadDebugDirectory()) {
                if ($entry.Type -ne 'CodeView') { continue }
                $cv = $image.ReadCodeViewDebugDirectoryData($entry)
                $key = 'pdb_' + $cv.Guid.ToString('N').ToUpperInvariant() + $cv.Age
                if (!$names[$name] -and !$errors[$key]) { continue }
                if ($cache -match "^$key=1#") { continue }
                $key
            }
            $stamp = $image.PEHeaders.CoffHeader.TimeDateStamp -band 0xffffffffL
            $size = $image.PEHeaders.PEHeader.SizeOfImage
        } finally {
            $image.Dispose()
        }
        foreach ($key in $keys) {
            $url = "https://ramensoftware.github.io/windhawk-mod-symbol-cache/$id/$key.txt"
            $response = Invoke-WebRequest -Uri $url -SkipHttpErrorCheck -TimeoutSec 20 -MaximumRetryCount 1
            if ($response.StatusCode -eq 404) { continue }
            $data = $response.Content.Trim()
            if ($response.StatusCode -ne 200 -or $data -match '[\r\n]' -or
                !$data.StartsWith("1#$name#x86-64_${stamp}_$size#", [StringComparison]::OrdinalIgnoreCase)) {
                throw "Mismatched symbol cache for $id ($name)"
            }
            $symbols[$key] = $data
        }
    }
    $symbols | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Stage "$id.symbols.json")
}
