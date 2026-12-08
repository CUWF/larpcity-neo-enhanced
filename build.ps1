# build.ps1 [-Preset msvc-debug] [-NoTest]: configure, build and run the unit
# tests inside the VS 2022 Build Tools environment.
#
# On this machine vcvars does not find the Windows SDK in the registry, so the
# SDK's include, lib and bin folders are added here (newest SDK installed).
param([string]$Preset = 'msvc-debug', [switch]$NoTest)
$ErrorActionPreference = 'Stop'
$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
$env:PATH = "$installer;$env:PATH"
$vs = & "$installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

$kits = "${env:ProgramFiles(x86)}\Windows Kits\10"
$sdk = (Get-ChildItem "$kits\Include" -Directory | Where-Object { Test-Path "$($_.FullName)\ucrt" } |
        Sort-Object { [version]$_.Name } | Select-Object -Last 1).Name
$inc = 'ucrt', 'um', 'shared', 'winrt', 'cppwinrt' | ForEach-Object { "$kits\Include\$sdk\$_" }
$lib = 'ucrt', 'um' | ForEach-Object { "$kits\Lib\$sdk\$_\x64" }

$cmd = "`"$vcvars`" >nul && set `"INCLUDE=!INCLUDE!;$($inc -join ';')`" && set `"LIB=!LIB!;$($lib -join ';')`" && " +
       "set `"PATH=$kits\bin\$sdk\x64;!PATH!`" && cmake --preset $Preset >nul && cmake --build --preset $Preset"
if (-not $NoTest) { $cmd += " && ctest --preset $Preset" }
cmd /v:on /c $cmd
exit $LASTEXITCODE
