# make_icon.ps1 — builds ramclean.ico (PNG-compressed 256 + 32-bit DIB entries)
# Run:  powershell -ExecutionPolicy Bypass -File make_icon.ps1

param(
    [string]$OutFile = (Join-Path $PSScriptRoot 'ramclean.ico'),
    [int]$Variant = 0,
    [string]$PreviewFile = ''
)

Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

public static class RamCleanIcon
{
    static GraphicsPath SparklePath(PointF c, float r)
    {
        PointF top = new PointF(c.X, c.Y - r);
        PointF right = new PointF(c.X + r, c.Y);
        PointF bottom = new PointF(c.X, c.Y + r);
        PointF left = new PointF(c.X - r, c.Y);
        float k = r / 3f;
        var p = new GraphicsPath();
        p.StartFigure();
        p.AddBezier(top, new PointF(c.X, c.Y - k), new PointF(c.X + k, c.Y), right);
        p.AddBezier(right, new PointF(c.X + k, c.Y), new PointF(c.X, c.Y + k), bottom);
        p.AddBezier(bottom, new PointF(c.X, c.Y + k), new PointF(c.X - k, c.Y), left);
        p.AddBezier(left, new PointF(c.X - k, c.Y), new PointF(c.X, c.Y - k), top);
        p.CloseFigure();
        return p;
    }

    static GraphicsPath RoundRectPath(RectangleF r, float radius)
    {
        float d = radius * 2f;
        var p = new GraphicsPath();
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
        p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
        p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }

    public static Bitmap Render(int size, int variant)
    {
        float s = size;
        var bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (var g = Graphics.FromImage(bmp))
        {
            g.Clear(Color.Transparent);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.CompositingQuality = CompositingQuality.HighQuality;

            // Tile
            float m = s * 0.03f;
            float rad = s * 0.235f;
            var tile = new RectangleF(m, m, s - 2 * m, s - 2 * m);
            using (var tilePath = RoundRectPath(tile, rad))
            {
                using (var fill = new LinearGradientBrush(
                    new PointF(0, 0), new PointF(0, s),
                    Color.FromArgb(255, 30, 34, 43), Color.FromArgb(255, 10, 12, 16)))
                {
                    g.FillPath(fill, tilePath);
                }
                float bw = Math.Max(1f, s * 0.02f);
                if (size >= 20)
                {
                    using (var pen = new Pen(Color.FromArgb(255, 52, 57, 69), bw))
                    {
                        pen.Alignment = PenAlignment.Inset;
                        g.DrawPath(pen, tilePath);
                    }
                }
                // Top inner highlight
                if (size >= 40)
                {
                    using (var hl = new Pen(Color.FromArgb(70, 255, 255, 255), 1f))
                    {
                        float y = m + bw + 1f;
                        g.DrawLine(hl, m + rad, y, s - m - rad, y);
                    }
                }
            }

            // Sparkles
            Color white = Color.FromArgb(255, 243, 244, 247);
            using (var brush = new SolidBrush(white))
            {
                if (variant == 1)
                {
                    // Sparkle above a memory bar
                    using (var big = SparklePath(new PointF(0.48f * s, 0.43f * s), 0.29f * s))
                        g.FillPath(brush, big);
                    if (size >= 24)
                        using (var small = SparklePath(new PointF(0.755f * s, 0.26f * s), 0.115f * s))
                            g.FillPath(brush, small);
                    else
                        using (var small = SparklePath(new PointF(0.76f * s, 0.24f * s), 0.10f * s))
                            g.FillPath(brush, small);

                    var track = new RectangleF(0.25f * s, 0.755f * s, 0.50f * s, 0.075f * s);
                    using (var trackPath = RoundRectPath(track, track.Height / 2f))
                    using (var trackBrush = new SolidBrush(Color.FromArgb(255, 58, 64, 77)))
                        g.FillPath(trackBrush, trackPath);
                    var fill = new RectangleF(0.25f * s, 0.755f * s, 0.31f * s, 0.075f * s);
                    using (var fillPath = RoundRectPath(fill, fill.Height / 2f))
                        g.FillPath(brush, fillPath);
                }
                else
                {
                    using (var big = SparklePath(new PointF(0.485f * s, 0.52f * s), 0.345f * s))
                        g.FillPath(brush, big);
                    using (var small = SparklePath(new PointF(0.765f * s, 0.255f * s), 0.115f * s))
                        g.FillPath(brush, small);
                    if (size >= 24)
                        using (var tiny = SparklePath(new PointF(0.745f * s, 0.745f * s), 0.058f * s))
                            g.FillPath(brush, tiny);
                }
            }
        }
        return bmp;
    }

    static byte[] EncodeDib(Bitmap bmp)
    {
        int w = bmp.Width, h = bmp.Height;
        using (var ms = new MemoryStream())
        using (var bw = new BinaryWriter(ms))
        {
            bw.Write((uint)40);
            bw.Write(w);
            bw.Write(h * 2);
            bw.Write((ushort)1);
            bw.Write((ushort)32);
            bw.Write((uint)0);
            bw.Write((uint)0);
            bw.Write(0);
            bw.Write(0);
            bw.Write((uint)0);
            bw.Write((uint)0);
            for (int y = h - 1; y >= 0; y--)
            {
                for (int x = 0; x < w; x++)
                {
                    Color c = bmp.GetPixel(x, y);
                    bw.Write(c.B);
                    bw.Write(c.G);
                    bw.Write(c.R);
                    bw.Write(c.A);
                }
            }
            int stride = ((w + 31) / 32) * 4;
            bw.Write(new byte[stride * h]);
            return ms.ToArray();
        }
    }

    static byte[] EncodePng(Bitmap bmp)
    {
        using (var ms = new MemoryStream())
        {
            bmp.Save(ms, ImageFormat.Png);
            return ms.ToArray();
        }
    }

    public static void BuildIco(string path, int variant)
    {
        int[] sizes = { 16, 20, 24, 32, 40, 48, 64, 128, 256 };
        byte[][] data = new byte[sizes.Length][];
        for (int i = 0; i < sizes.Length; i++)
        {
            using (Bitmap bmp = Render(sizes[i], variant))
            {
                data[i] = sizes[i] >= 256 ? EncodePng(bmp) : EncodeDib(bmp);
            }
        }
        using (var fs = new FileStream(path, FileMode.Create, FileAccess.Write))
        using (var bw = new BinaryWriter(fs))
        {
            bw.Write((ushort)0);
            bw.Write((ushort)1);
            bw.Write((ushort)sizes.Length);
            uint offset = (uint)(6 + 16 * sizes.Length);
            for (int i = 0; i < sizes.Length; i++)
            {
                bw.Write((byte)(sizes[i] >= 256 ? 0 : sizes[i]));
                bw.Write((byte)(sizes[i] >= 256 ? 0 : sizes[i]));
                bw.Write((byte)0);
                bw.Write((byte)0);
                bw.Write((ushort)1);
                bw.Write((ushort)32);
                bw.Write((uint)data[i].Length);
                bw.Write(offset);
                offset += (uint)data[i].Length;
            }
            for (int i = 0; i < sizes.Length; i++) bw.Write(data[i]);
        }
    }

    public static void BuildPreview(string path, int variant)
    {
        int[] sizes = { 128, 64, 48, 32, 24, 16 };
        int w = 760, h = 340;
        using (var sheet = new Bitmap(w, h, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(sheet))
        {
            g.Clear(Color.FromArgb(255, 240, 241, 243));
            g.FillRectangle(new SolidBrush(Color.FromArgb(255, 13, 15, 19)), 0, 170, w, 170);
            for (int row = 0; row < 2; ++row)
            {
                int x = 24;
                foreach (int sz in sizes)
                {
                    using (Bitmap icon = Render(sz, variant))
                    {
                        g.DrawImage(icon, x, 20 + row * 170 + (128 - sz) / 2, sz, sz);
                    }
                    x += sz + 20;
                }
            }
            sheet.Save(path, ImageFormat.Png);
        }
    }
}
"@

if ($Variant -eq 0 -and $PreviewFile -eq '') {
    [RamCleanIcon]::BuildIco($OutFile, 0)
    Write-Host "built $OutFile"
}
if ($Variant -eq 1 -and $PreviewFile -eq '') {
    [RamCleanIcon]::BuildIco($OutFile, 1)
    Write-Host "built $OutFile"
}
if ($PreviewFile -ne '') {
    [RamCleanIcon]::BuildPreview($PreviewFile, $Variant)
    Write-Host "built $PreviewFile"
}
