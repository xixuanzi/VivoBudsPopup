# Regenerates the embedded artwork from the HTML/SVG sources using Edge headless.
# Requires Microsoft Edge. Run from anywhere: powershell -File tools\render_assets.ps1
$ErrorActionPreference = 'Stop'

$root = Split-Path $PSScriptRoot -Parent
$assets = Join-Path $root 'assets'
$edgeCandidates = @(
    'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
    'C:\Program Files\Microsoft\Edge\Application\msedge.exe'
)
$edge = $edgeCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $edge) { throw '未找到 Microsoft Edge，无法渲染界面素材。' }

$profile = Join-Path $env:TEMP 'VivoBudsPopup_edge_profile'
$indexUrl = ([System.Uri](Join-Path $assets 'card.html')).AbsoluteUri
$miniUrl = ([System.Uri](Join-Path $assets 'mini.html')).AbsoluteUri

function Render-Page([string]$url, [string]$outFile, [int]$width, [int]$height, [int]$scale) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $edge --headless=new --disable-gpu --hide-scrollbars --no-first-run `
        "--user-data-dir=$profile" --default-background-color=00000000 `
        "--window-size=$width,$height" "--force-device-scale-factor=$scale" `
        "--screenshot=$outFile" $url 2>&1 | Out-Null
    $ErrorActionPreference = $previous
    if (-not (Test-Path $outFile)) { throw "渲染失败: $outFile" }
    Write-Output ("已生成 {0}" -f $outFile)
}

Render-Page ($indexUrl + '?theme=light') (Join-Path $assets 'card_light.png') 480 426 2
Render-Page ($indexUrl + '?theme=dark')  (Join-Path $assets 'card_dark.png')  480 426 2
Render-Page ($miniUrl + '?theme=light')  (Join-Path $assets 'mini_light.png') 304 104 2
Render-Page ($miniUrl + '?theme=dark')   (Join-Path $assets 'mini_dark.png')  304 104 2
Render-Page (([System.Uri](Join-Path $assets 'icon.html')).AbsoluteUri) (Join-Path $assets 'icon_256.png') 256 256 1

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'make_ico.ps1')
