# make_emblem.ps1 - turns the supplied "Engraved Great Seal Emblem.png" into the asset the overlay
# loads at runtime (assets/emblem.png).
#
# The source is a 1275x1234 24bpp image: black engraving on a light checkerboard (the checker is
# baked into the pixels, there is no alpha channel). The overlay draws on near-black panels, so the
# engraving is re-keyed to white line art with an alpha channel taken from how dark each pixel is:
# pure ink becomes fully opaque, the light background, including the checker, becomes transparent.
#
# Regenerate with:
#   powershell -NoProfile -File tools/make_emblem.ps1 -Source <path to the seal png> -Size 192

param(
    [Parameter(Mandatory = $true)][string]$Source,
    [int]$Size = 192,
    # Fractions of the source to keep, for the small mark that drops the banners and keeps the
    # pyramid and eye, which is the only part that survives being drawn at 24-28 px.
    [double]$CropLeft = 0.0,
    [double]$CropTop = 0.0,
    [double]$CropRight = 1.0,
    [double]$CropBottom = 1.0,
    [string]$Out = ""
)

if ([string]::IsNullOrEmpty($Out)) {
    $here = Split-Path -Parent $MyInvocation.MyCommand.Path
    $Out = Join-Path (Split-Path $here -Parent) "assets\emblem.png"
}

Add-Type -AssemblyName System.Drawing

$code = @"
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public static class EmblemKey {
    // ink = darkest value that is still engraving, paper = the lightest checker square.
    const double Ink = 0.06;
    const double Paper = 0.78;

    public static void Run(string source, string dest, int size,
                           double left, double top, double right, double bottom) {
        using (var src = new Bitmap(source))
        using (var dst = new Bitmap(size, size, PixelFormat.Format32bppArgb)) {
            var srcRect = new Rectangle(
                (int)Math.Round(src.Width * left), (int)Math.Round(src.Height * top),
                (int)Math.Round(src.Width * (right - left)),
                (int)Math.Round(src.Height * (bottom - top)));
            using (var g = Graphics.FromImage(dst)) {
                g.InterpolationMode = System.Drawing.Drawing2D.InterpolationMode.HighQualityBicubic;
                g.PixelOffsetMode = System.Drawing.Drawing2D.PixelOffsetMode.HighQuality;
                g.DrawImage(src, new Rectangle(0, 0, size, size), srcRect, GraphicsUnit.Pixel);
            }
            var rect = new Rectangle(0, 0, size, size);
            var data = dst.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
            try {
                int bytes = Math.Abs(data.Stride) * size;
                byte[] buffer = new byte[bytes];
                Marshal.Copy(data.Scan0, buffer, 0, bytes);
                for (int y = 0; y < size; y++) {
                    int row = y * data.Stride;
                    for (int x = 0; x < size; x++) {
                        int i = row + x * 4;
                        double luma = (0.114 * buffer[i + 0] + 0.587 * buffer[i + 1] + 0.299 * buffer[i + 2]) / 255.0;
                        double a = (Paper - luma) / (Paper - Ink);
                        if (a < 0.0) a = 0.0;
                        if (a > 1.0) a = 1.0;
                        // Slight gamma so thin engraving lines survive the downscale.
                        a = Math.Pow(a, 0.82);
                        buffer[i + 0] = 255;
                        buffer[i + 1] = 255;
                        buffer[i + 2] = 255;
                        buffer[i + 3] = (byte)Math.Round(a * 255.0);
                    }
                }
                Marshal.Copy(buffer, 0, data.Scan0, bytes);
            } finally {
                dst.UnlockBits(data);
            }
            System.IO.Directory.CreateDirectory(System.IO.Path.GetDirectoryName(dest));
            dst.Save(dest, ImageFormat.Png);
        }
    }
}
"@

Add-Type -TypeDefinition $code -ReferencedAssemblies System.Drawing
[EmblemKey]::Run($Source, $Out, $Size, $CropLeft, $CropTop, $CropRight, $CropBottom)
Write-Output ("wrote " + $Out)
