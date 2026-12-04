param(
    [switch]$Test
)

$ErrorActionPreference = 'Stop'

$zig = Get-Command zig -ErrorAction SilentlyContinue
if (-not $zig) {
    $env:Path = [System.Environment]::GetEnvironmentVariable("Path","Machine") + ";" +
                [System.Environment]::GetEnvironmentVariable("Path","User")
    $zig = Get-Command zig -ErrorAction SilentlyContinue
}
if (-not $zig) {
    throw "zig not found in PATH."
}

New-Item -ItemType Directory -Force -Path build | Out-Null

$common = @(
    'cc', '-target', 'x86_64-windows-gnu', '-std=c11',
    '-DUNICODE', '-D_UNICODE',
    '-Wall', '-Wextra', '-Wpedantic'
)

if ($Test) {
    $testArgs = $common + @(
        '-O1', '-UNDEBUG', '-Isrc',
        'tests/test_core.c', 'src/metrics.c', 'src/overlay.c',
        'src/collect.c', 'src/collect_sys.c', 'src/collect_cpu_temp.c',
        'src/collect_net.c', 'src/collect_gpu.c', 'src/tray.c',
        '-o', 'build/test_core.exe',
        '-luser32', '-lgdi32', '-lshell32', '-liphlpapi', '-ladvapi32'
    )
    & $zig.Source @testArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & .\build\test_core.exe
    exit $LASTEXITCODE
}

$releaseArgs = $common + @(
    '-Os', '-fno-asynchronous-unwind-tables',
    '-ffunction-sections', '-fdata-sections',
    '-municode',
    '-Isrc',
    'src/main.c', 'src/metrics.c', 'src/overlay.c', 'src/tray.c',
    'src/collect.c', 'src/collect_sys.c', 'src/collect_cpu_temp.c',
    'src/collect_net.c', 'src/collect_gpu.c',
    '-o', 'build/resource-usage.exe',
    '-Wl,--subsystem,windows,--gc-sections,-s',
    '-luser32', '-lgdi32', '-lshell32', '-liphlpapi', '-ladvapi32'
)
& $zig.Source @releaseArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$size = (Get-Item build/resource-usage.exe).Length
Write-Host "Built build/resource-usage.exe ($size bytes)"
