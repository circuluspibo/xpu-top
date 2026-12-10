<#
  XPU-TOP installer (Windows 10 / 11)

  Builds xpu-top.exe with MSVC (cl.exe, found through vswhere) or MinGW-w64
  (g++), copies it to %LOCALAPPDATA%\Programs\xpu-top and adds that folder to
  the user PATH, so `xpu-top` runs from any terminal.  No administrator rights
  are needed.

    powershell -ExecutionPolicy Bypass -File install.ps1
    powershell -ExecutionPolicy Bypass -File install.ps1 -Uninstall
    powershell -ExecutionPolicy Bypass -File install.ps1 -InstallDir C:\Tools\xpu-top

  One line, without cloning (fetches the source from GitHub):
    & ([scriptblock]::Create((irm https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.ps1)))

  Copyright 2026 Circulus Inc
#>
param(
    [string]$InstallDir = "$env:LOCALAPPDATA\Programs\xpu-top",
    [switch]$Uninstall,
    [switch]$NoPath
)
$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'SilentlyContinue'    # PS 5.1's progress bar makes downloads crawl
try { [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor 3072 } catch {}  # TLS 1.2
$RepoRaw = if ($env:XPU_TOP_RAW) { $env:XPU_TOP_RAW } else { 'https://raw.githubusercontent.com/circuluspibo/xpu-top/main' }
$Exe = 'xpu-top.exe'

function Step($m) { Write-Host "`n==> $m" -ForegroundColor Cyan }
function Say($m)  { Write-Host "  $m" }

# The user PATH is read and written RAW (REG_EXPAND_SZ): the .NET Environment
# API returns it expanded and writes it back as REG_SZ, which would freeze
# entries like %USERPROFILE%\... forever.
function Get-UserPath {
    $k = Get-Item -Path 'HKCU:\Environment'
    $k.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
}
function Set-UserPath($v) {
    Set-ItemProperty -Path 'HKCU:\Environment' -Name Path -Value $v -Type ExpandString
    # Tell running Explorer / terminals that the environment changed.
    try {
        Add-Type -Namespace XpuTop -Name Native -MemberDefinition '[DllImport("user32.dll", CharSet=CharSet.Auto)] public static extern IntPtr SendMessageTimeout(IntPtr h, uint m, UIntPtr w, string l, uint f, uint t, out UIntPtr r);' -ErrorAction SilentlyContinue
        $r = [UIntPtr]::Zero
        [void][XpuTop.Native]::SendMessageTimeout([IntPtr]0xffff, 0x1A, [UIntPtr]::Zero, 'Environment', 2, 2000, [ref]$r)
    } catch {}
}

# Native ARM64 Windows (Snapdragon X, NVIDIA N1X): build an ARM64 binary.  An
# x64 build would run under emulation and could not load an ARM64-only
# nvml.dll.
$Arm64 = $false
try {
    $Arm64 = ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE -eq 'ARM64')
} catch {}

if ($Uninstall) {
    Step "Removing xpu-top"
    if (Test-Path $InstallDir) { Remove-Item -Recurse -Force $InstallDir; Say "removed $InstallDir" }
    $p = Get-UserPath
    if ($p) {
        $parts = $p.Split(';') | Where-Object { $_ -and ($_.TrimEnd('\') -ne $InstallDir.TrimEnd('\')) }
        Set-UserPath ($parts -join ';'); Say "PATH entry removed"
    }
    return      # not "exit": in the one-line install that would close the user's window
}

Write-Host "XPU-TOP installer - Copyright 2026 Circulus Inc"
$work = Join-Path ([IO.Path]::GetTempPath()) ("xpu-top-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    # ---- source -----------------------------------------------------------
    $here = if ($PSScriptRoot) { $PSScriptRoot } else { '' }
    if ($here -and (Test-Path (Join-Path $here 'xpu_top.cpp'))) {
        $src = Join-Path $here 'xpu_top.cpp'
        Say "source: $src"
    } else {
        Step "Fetching the source"
        $src = Join-Path $work 'xpu_top.cpp'
        Invoke-WebRequest -UseBasicParsing -Uri "$RepoRaw/xpu_top.cpp" -OutFile $src
        if (-not (Select-String -Path $src -Pattern 'XPU_TOP_VERSION' -Quiet)) { throw "download did not look like xpu_top.cpp" }
        Say "source: $RepoRaw/xpu_top.cpp"
    }

    # ---- compiler and build -----------------------------------------------
    Step "Building"
    $out = Join-Path $work $Exe
    $built = $false

    # MSVC: use the newest Visual Studio / Build Tools with the C++ workload.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -and (Test-Path $vswhere)) {
        $comp = if ($Arm64) { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
        $bat  = if ($Arm64) { 'vcvarsarm64.bat' } else { 'vcvars64.bat' }
        $vs = & $vswhere -latest -products * -requires $comp -property installationPath
        if ($vs) {
            $vcvars = Join-Path $vs ('VC\Auxiliary\Build\' + $bat)
            if (Test-Path $vcvars) {
                Say ("compiler: MSVC ($vs)" + $(if ($Arm64) { ' - ARM64' } else { '' }))
                $cmd = "`"$vcvars`" >nul && cd /d `"$work`" && cl /nologo /EHsc /O2 /std:c++17 /utf-8 /DUNICODE /D_UNICODE `"$src`" /Fe:$Exe /link pdh.lib dxgi.lib dxguid.lib powrprof.lib advapi32.lib version.lib gdi32.lib"
                cmd /c $cmd | Out-Host
                $built = Test-Path $out
            }
        }
    }
    if (-not $built -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        Say "compiler: cl.exe (from PATH)"
        Push-Location $work
        cl /nologo /EHsc /O2 /std:c++17 /utf-8 /DUNICODE /D_UNICODE "$src" /Fe:$Exe /link pdh.lib dxgi.lib dxguid.lib powrprof.lib advapi32.lib version.lib gdi32.lib | Out-Host
        Pop-Location
        $built = Test-Path $out
    }
    if (-not $built -and (Get-Command g++ -ErrorAction SilentlyContinue)) {
        Say "compiler: MinGW-w64 g++"
        # -static: the exe then needs no MinGW runtime DLLs next to it.
        & g++ -O2 -std=c++17 -static -o $out $src -lpdh -ldxgi -ldxguid -lpowrprof -ladvapi32 -lole32 -lversion -lgdi32
        $built = Test-Path $out
    }
    # MSYS2 clangarm64 / llvm-mingw ship clang++ rather than g++.
    if (-not $built -and (Get-Command clang++ -ErrorAction SilentlyContinue)) {
        Say "compiler: clang++ (MinGW)"
        & clang++ -O2 -std=c++17 -static -o $out $src -lpdh -ldxgi -ldxguid -lpowrprof -ladvapi32 -lole32 -lversion -lgdi32
        $built = Test-Path $out
    }
    if (-not $built) {
        throw @"
No working C++ compiler found.  Install one of:
  - Visual Studio Build Tools with "Desktop development with C++":
      winget install Microsoft.VisualStudio.2022.BuildTools --override "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive"
  - MinGW-w64 (e.g. MSYS2: pacman -S mingw-w64-ucrt-x86_64-gcc, then add ucrt64\bin to PATH;
    on ARM64: pacman -S mingw-w64-clang-aarch64-clang, then add clangarm64\bin)
and run this installer again.
"@
    }
    $ver = (& $out -V | Select-Object -First 1)
    Say "built: $ver"

    # ---- install ------------------------------------------------------------
    Step "Installing to $InstallDir"
    New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
    Copy-Item -Force $out (Join-Path $InstallDir $Exe)
    Say "installed $(Join-Path $InstallDir $Exe)"

    if (-not $NoPath) {
        $p = Get-UserPath
        $have = $p -and ($p.Split(';') | Where-Object { $_.TrimEnd('\') -eq $InstallDir.TrimEnd('\') })
        if (-not $have) {
            Set-UserPath ((@($p, $InstallDir) | Where-Object { $_ }) -join ';')
            $env:Path = "$env:Path;$InstallDir"
            Say "added to the user PATH - open a new terminal to use it everywhere"
        }
    }

    Step "Done"
    Say "xpu-top            one snapshot"
    Say "xpu-top -l         live view"
    Say "Run from an elevated terminal if GPU Engine counters come back empty."
    Say "Uninstall: install.ps1 -Uninstall"
}
finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
