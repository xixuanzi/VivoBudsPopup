param(
    [string]$Source = "$PSScriptRoot\..\assets\icon_256.png",
    [string]$Output = "$PSScriptRoot\..\assets\app.ico"
)
Add-Type -AssemblyName System.Drawing

$src = [System.Drawing.Bitmap]::FromFile((Resolve-Path $Source))
$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$entries = @()

foreach ($size in $sizes) {
    if ($size -eq 256) {
        $data = [System.IO.File]::ReadAllBytes((Resolve-Path $Source))
    } else {
        $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $g.DrawImage($src, 0, 0, $size, $size)
        $g.Dispose()

        $rect = New-Object System.Drawing.Rectangle 0, 0, $size, $size
        $bd = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $pixels = New-Object byte[] ($bd.Stride * $size)
        [System.Runtime.InteropServices.Marshal]::Copy($bd.Scan0, $pixels, 0, $pixels.Length)
        $bmp.UnlockBits($bd)
        $bmp.Dispose()

        $ms = New-Object System.IO.MemoryStream
        $bw = New-Object System.IO.BinaryWriter $ms
        # BITMAPINFOHEADER
        $bw.Write([uint32]40)
        $bw.Write([int32]$size)
        $bw.Write([int32]($size * 2))
        $bw.Write([uint16]1)
        $bw.Write([uint16]32)
        $bw.Write([uint32]0)
        $bw.Write([uint32]($size * $size * 4))
        $bw.Write([int32]0); $bw.Write([int32]0)
        $bw.Write([uint32]0); $bw.Write([uint32]0)
        # XOR mask, bottom-up BGRA
        for ($y = $size - 1; $y -ge 0; $y--) {
            $bw.Write($pixels, $y * $bd.Stride, $size * 4)
        }
        # AND mask, 1bpp, padded to 4 bytes per row, all zero (alpha channel drives transparency)
        $andStride = [int]([math]::Ceiling($size / 32.0) * 4)
        $and = New-Object byte[] ($andStride * $size)
        $bw.Write($and)
        $bw.Flush()
        $data = $ms.ToArray()
        $bw.Dispose(); $ms.Dispose()
    }
    $entries += [pscustomobject]@{ Size = $size; Data = $data }
}
$src.Dispose()

$outPath = [System.IO.Path]::GetFullPath($Output)
$fs = [System.IO.File]::Create($outPath)
$w = New-Object System.IO.BinaryWriter $fs
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$entries.Count)
$offset = 6 + 16 * $entries.Count
foreach ($e in $entries) {
    $dim = if ($e.Size -ge 256) { 0 } else { $e.Size }
    $w.Write([byte]$dim); $w.Write([byte]$dim); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]$e.Data.Length)
    $w.Write([uint32]$offset)
    $offset += $e.Data.Length
}
foreach ($e in $entries) { $w.Write($e.Data) }
$w.Flush(); $w.Dispose(); $fs.Dispose()
Write-Output ("Wrote {0} ({1} bytes)" -f $outPath, (Get-Item $outPath).Length)
