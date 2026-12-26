$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dist = Join-Path $root 'dist'
$vodkaMods = 'C:\Users\parla\AppData\Local\VODKA\mods'
New-Item -ItemType Directory -Force -Path $dist | Out-Null

$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$wv2Lib = Join-Path $root 'third_party\webview2\WebView2LoaderStatic.lib'
if (-not (Test-Path $wv2Lib)) { throw "WebView2LoaderStatic.lib not found at $wv2Lib" }

$bat = Join-Path $dist '_build.bat'
@"
call "$vcvars" >nul
rc.exe /nologo /fo "$dist\yutv.res" "$root\src\yutv.rc"
if errorlevel 1 exit /b 1
cl.exe /nologo /O2 /MT /std:c++20 /utf-8 /W3 /WX- /LD /EHsc "$root\src\yutv.cpp" /Fo"$dist\yutv.obj" /Fe"$dist\yutv.asi" /link /DLL "$dist\yutv.res" "$wv2Lib" user32.lib gdi32.lib psapi.lib kernel32.lib ole32.lib oleaut32.lib shell32.lib comdlg32.lib comctl32.lib dwmapi.lib advapi32.lib shlwapi.lib version.lib ws2_32.lib winhttp.lib d3d11.lib dxgi.lib runtimeobject.lib mmdevapi.lib
"@ | Set-Content -Path $bat -Encoding ASCII

& cmd.exe /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }

Remove-Item -Force -ErrorAction SilentlyContinue "$dist\*.obj", "$dist\*.exp", "$dist\*.lib", "$dist\*.res", $bat
Copy-Item -Force "$root\yutv.toml" "$dist\yutv.toml"

if (Test-Path $vodkaMods) {
    Copy-Item -Force "$dist\yutv.asi" "$vodkaMods\yutv.asi"
    Copy-Item -Force "$dist\yutv.toml" "$vodkaMods\yutv.toml"
    Write-Host "Installed YuTV -> $vodkaMods"
}
Get-ChildItem $dist -File | Select-Object FullName, Length, LastWriteTime | Format-Table -AutoSize