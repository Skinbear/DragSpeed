$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot
$BuildDir    = Join-Path $ProjectRoot "build"

# Locate CMake
$CmakeExe = "cmake"
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    $DefaultCmake = "C:\Program Files\CMake\bin\cmake.exe"
    if (Test-Path $DefaultCmake) {
        $env:PATH = "C:\Program Files\CMake\bin;" + $env:PATH
        $CmakeExe = $DefaultCmake
    } else {
        throw "CMake not found. Please ensure CMake is installed."
    }
}

# Locate LLVM-MinGW UCRT toolchain if cl/clang++ is not already in PATH
if (-not (Get-Command clang++ -ErrorAction SilentlyContinue) -and -not (Get-Command cl -ErrorAction SilentlyContinue)) {
    $WingetPkgRoot = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Packages"
    $ClangBin = Get-ChildItem -Path $WingetPkgRoot -Recurse -Filter "x86_64-w64-mingw32-clang++.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($ClangBin) {
        $ToolchainBin = $ClangBin.DirectoryName
        $env:PATH = "$ToolchainBin;" + $env:PATH
        Write-Host "[DragSpeed] Using LLVM-MinGW toolchain at: $ToolchainBin" -ForegroundColor Cyan
    }
}

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

if (Get-Command mingw32-make -ErrorAction SilentlyContinue) {
    & $CmakeExe -S $ProjectRoot -B $BuildDir -G "MinGW Makefiles" `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang `
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++ `
        -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with code $LASTEXITCODE" }
} else {
    & $CmakeExe -S $ProjectRoot -B $BuildDir -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with code $LASTEXITCODE" }
}

& $CmakeExe --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed with code $LASTEXITCODE" }

Write-Host "`n[DragSpeed] Build succeeded! Output plugins:" -ForegroundColor Green
Get-ChildItem -Path (Join-Path $ProjectRoot "dist\DragSpeed") -Filter "*.aex" | Format-Table Name, Length, LastWriteTime -AutoSize
