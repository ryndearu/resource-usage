param(
    [switch]$Test,
    [switch]$Sanitize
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

$common = @(
    'cc', '-target', 'x86_64-windows-gnu', '-std=c11',
    '-DUNICODE', '-D_UNICODE',
    '-Wall', '-Wextra', '-Wpedantic'
)

if ($Sanitize) {
    New-Item -ItemType Directory -Force -Path build-san | Out-Null
    $sanArgs = $common + @(
        '-O1', '-g', '-UNDEBUG',
        '-fsanitize=undefined', '-fno-sanitize-recover=all',
        '-Isrc',
        'tests/test_core.c', 'src/metrics.c', 'src/text_alpha.c',
        '-o', 'build-san/test_core.exe'
    )
    & $zig.Source @sanArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & .\build-san\test_core.exe
    exit $LASTEXITCODE
}

New-Item -ItemType Directory -Force -Path build | Out-Null

if ($Test) {
    $testArgs = $common + @(
        '-O1', '-UNDEBUG', '-Isrc',
        'tests/test_core.c', 'src/metrics.c', 'src/text_alpha.c',
        '-o', 'build/test_core.exe'
    )
    & $zig.Source @testArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & .\build\test_core.exe
    exit $LASTEXITCODE
}

$objDir = 'build/obj'
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

$releaseFlags = $common + @(
    '-Oz', '-fomit-frame-pointer', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
    '-ffunction-sections', '-fdata-sections', '-Isrc', '-c'
)

$sources = @(
    'src/main.c', 'src/metrics.c', 'src/text_alpha.c', 'src/config.c',
    'src/surface.c', 'src/overlay.c', 'src/tray.c',
    'src/collect.c', 'src/collect_sys.c', 'src/collect_cpu_temp.c',
    'src/collect_net.c', 'src/collect_gpu.c'
)

$objs = @()
foreach ($src in $sources) {
    $obj = Join-Path $objDir (([IO.Path]::GetFileNameWithoutExtension($src)) + '.o')
    & $zig.Source @($releaseFlags + @('-flto', $src, '-o', $obj))
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $objs += $obj
}

$crtObj = Join-Path $objDir 'crt_min.o'
& $zig.Source @($releaseFlags + @('-fno-builtin', 'src/crt_min.c', '-o', $crtObj))
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$objs += $crtObj

$linkArgs = @(
    'cc', '-target', 'x86_64-windows-gnu', '-nostdlib', '-flto'
) + $objs + @(
    '-o', 'build/resource-usage.exe',
    '-Wl,--subsystem,windows,--gc-sections,-s,-e,mainCRTStartup',
    '-lkernel32', '-luser32', '-lgdi32', '-lshell32'
)
& $zig.Source @linkArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Remove-Item -Recurse -Force $objDir -ErrorAction SilentlyContinue

if (Test-Path 'modules') {
    New-Item -ItemType Directory -Force -Path 'build/modules' | Out-Null
    Copy-Item -Force 'modules/*.bin' 'build/modules/' -ErrorAction SilentlyContinue
}

$size = (Get-Item build/resource-usage.exe).Length
Write-Host "Built build/resource-usage.exe ($size bytes)"
