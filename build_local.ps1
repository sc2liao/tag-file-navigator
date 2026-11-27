# One-step local build for Tag Navigator on Windows.
#
# Prerequisite: Qt installed with the Qt Online Installer, with these ticked:
#   - Qt 6.x  ->  "MinGW 64-bit"
#   - Developer and Designer Tools -> "MinGW ... 64-bit", "CMake", "Ninja"
#
# Run:   powershell -ExecutionPolicy Bypass -File build_local.ps1
# Result: dist\TagNavigator\TagNavigator.exe  (Qt DLLs included, can be copied anywhere)
#
# If Qt is not in C:\Qt:  $env:QT_ROOT = 'D:\Qt'; .\build_local.ps1

$ErrorActionPreference = 'Stop'
$root   = $PSScriptRoot
$qtRoot = if ($env:QT_ROOT) { $env:QT_ROOT } else { 'C:\Qt' }

function Newest($pattern) {
    Get-ChildItem -Path $pattern -ErrorAction SilentlyContinue |
        Sort-Object { [version]($_.FullName -replace '.*?(\d+\.\d+(\.\d+)?).*', '$1') } -Descending |
        Select-Object -First 1
}
function Check($step) { if ($LASTEXITCODE -ne 0) { throw "$step failed (exit code $LASTEXITCODE)" } }

$kit = Newest "$qtRoot\6.*\mingw_64"
if (-not $kit) { throw "No Qt 6 'mingw_64' kit found under $qtRoot. Install it with the Qt Online Installer (see the top of this script)." }

$gpp = Get-ChildItem "$qtRoot\Tools\mingw*_64\bin\g++.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $gpp) { throw "No MinGW compiler found under $qtRoot\Tools. Tick 'MinGW ... 64-bit' under Developer and Designer Tools in the Qt installer." }

$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if (-not $cmake) { $cmake = Get-ChildItem "$qtRoot\Tools\CMake_64\bin\cmake.exe" -ErrorAction SilentlyContinue | Select-Object -First 1 }
if (-not $cmake) { throw "CMake not found. Tick 'CMake' under Developer and Designer Tools in the Qt installer." }
$cmakeExe = if ($cmake.Source) { $cmake.Source } else { $cmake.FullName }

$ninja = Get-Command ninja -ErrorAction SilentlyContinue
if (-not $ninja) { $ninja = Get-ChildItem "$qtRoot\Tools\Ninja\ninja.exe" -ErrorAction SilentlyContinue | Select-Object -First 1 }
if (-not $ninja) { throw "Ninja not found. Tick 'Ninja' under Developer and Designer Tools in the Qt installer." }
$ninjaDir = Split-Path ($(if ($ninja.Source) { $ninja.Source } else { $ninja.FullName }))

# Everything below uses only these tools, put first on PATH for this session.
$env:PATH = "$($kit.FullName)\bin;$($gpp.DirectoryName);$ninjaDir;" + (Split-Path $cmakeExe) + ";$env:PATH"

Write-Host "Qt kit : $($kit.FullName)"
Write-Host "Compiler: $($gpp.FullName)"
Write-Host "CMake  : $cmakeExe"

& $cmakeExe -S $root -B "$root\build" -G Ninja -DCMAKE_BUILD_TYPE=Release `
    "-DCMAKE_PREFIX_PATH=$($kit.FullName)" "-DCMAKE_CXX_COMPILER=$($gpp.FullName)"
Check 'Configure'

& $cmakeExe --build "$root\build" --parallel
Check 'Build'

& (Join-Path (Split-Path $cmakeExe) 'ctest.exe') --test-dir "$root\build" --output-on-failure
Check 'Tests'

$dist = "$root\dist\TagNavigator"
New-Item -ItemType Directory -Force $dist | Out-Null
Copy-Item "$root\build\TagNavigator.exe" $dist -Force
& "$($kit.FullName)\bin\windeployqt.exe" --release --no-translations "$dist\TagNavigator.exe"
Check 'windeployqt'

Write-Host ""
Write-Host "Done. Run: $dist\TagNavigator.exe"
