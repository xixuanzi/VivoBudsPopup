$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$buildDir = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

function Find-Tool([string]$name) {
    $cmd = Get-Command $name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $fallback = Join-Path 'C:\msys64\ucrt64\bin' ($name + '.exe')
    if (Test-Path $fallback) { return $fallback }
    throw "找不到编译工具 $name，请安装 MSYS2 UCRT64 工具链并加入 PATH。"
}

$gxx = Find-Tool 'g++'
$windres = Find-Tool 'windres'
$res = Join-Path $buildDir 'app.res'
$exe = Join-Path $root 'VivoBudsPopup.exe'

& $windres -I $root -I (Join-Path $root 'src') -O coff `
    -i (Join-Path $root 'src\app.rc') -o $res
if ($LASTEXITCODE -ne 0) { throw 'windres 编译资源失败' }

$sources = @(
    (Join-Path $root 'src\main.cpp'),
    (Join-Path $root 'src\bluetooth.cpp'),
    (Join-Path $root 'src\popup.cpp'),
    (Join-Path $root 'src\minibar.cpp'),
    (Join-Path $root 'src\log.cpp')
)
$argsList = @(
    '-std=c++17', '-O2', '-municode', '-mwindows',
    '-static', '-static-libgcc', '-static-libstdc++',
    '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-DNOMINMAX',
    '-finput-charset=UTF-8',
    '-I', (Join-Path $root 'src'),
    '-o', $exe
) + $sources + @(
    $res,
    '-lgdiplus', '-lole32', '-luser32', '-lgdi32', '-lshell32',
    '-lws2_32', '-lbthprops', '-ladvapi32'
)

& $gxx @argsList
if ($LASTEXITCODE -ne 0) { throw 'g++ 编译失败' }

$info = Get-Item $exe
Write-Output ("已生成 {0} ({1:N0} 字节)" -f $info.FullName, $info.Length)
