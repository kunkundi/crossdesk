using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Text.RegularExpressions;
using System.Windows.Forms;

namespace CrossDeskUU
{
    internal sealed partial class MainForm
    {
        private bool paintingDialog = false;

        // ---------------- Fluent palette ----------------
        private Color BgMain { get { return dark ? Color.FromArgb(13, 20, 32) : Color.FromArgb(245, 248, 252); } }
        private Color BgSidebar { get { return dark ? Color.FromArgb(17, 25, 39) : Color.FromArgb(252, 253, 255); } }
        private Color BgSidebarActive { get { return dark ? Color.FromArgb(26, 43, 70) : Color.FromArgb(234, 242, 255); } }
        private Color BgCard { get { return dark ? Color.FromArgb(21, 31, 48) : Color.White; } }
        private Color BgInput { get { return dark ? Color.FromArgb(15, 23, 38) : Color.FromArgb(245, 248, 252); } }
        private Color Border { get { return dark ? Color.FromArgb(36, 48, 69) : Color.FromArgb(232, 238, 246); } }
        private Color Divider { get { return dark ? Color.FromArgb(31, 43, 62) : Color.FromArgb(238, 243, 249); } }
        private Color TextPrimary { get { return dark ? Color.FromArgb(232, 238, 248) : Color.FromArgb(32, 43, 60); } }
        private Color TextSecondary { get { return dark ? Color.FromArgb(154, 169, 190) : Color.FromArgb(95, 111, 134); } }
        private Color TextMuted { get { return dark ? Color.FromArgb(110, 127, 150) : Color.FromArgb(138, 153, 173); } }
        private Color Accent { get { return dark ? Color.FromArgb(59, 135, 255) : Color.FromArgb(40, 120, 245); } }
        private Color AccentHover { get { return dark ? Color.FromArgb(90, 155, 255) : Color.FromArgb(23, 104, 232); } }
        private Color AccentPressed { get { return dark ? Color.FromArgb(40, 110, 230) : Color.FromArgb(20, 91, 203); } }
        private Color AccentSoft { get { return dark ? Color.FromArgb(26, 44, 73) : Color.FromArgb(238, 245, 255); } }
        private Color AccentBorder { get { return dark ? Color.FromArgb(42, 71, 116) : Color.FromArgb(212, 228, 252); } }
        private Color Hover { get { return dark ? Color.FromArgb(26, 38, 56) : Color.FromArgb(240, 245, 252); } }
        private Color Success { get { return dark ? Color.FromArgb(58, 211, 155) : Color.FromArgb(22, 185, 120); } }
        private Color SuccessSoft { get { return dark ? Color.FromArgb(21, 48, 44) : Color.FromArgb(232, 249, 241); } }
        private Color Warning { get { return dark ? Color.FromArgb(244, 184, 96) : Color.FromArgb(233, 162, 59); } }
        private Color Danger { get { return dark ? Color.FromArgb(255, 107, 107) : Color.FromArgb(229, 72, 77); } }
        private Color DangerSoft { get { return dark ? Color.FromArgb(56, 30, 36) : Color.FromArgb(254, 240, 240); } }

        // ---------------- Shared layout helpers ----------------
        private void ConnectLayout(int w, out Rectangle card, out Rectangle idR, out Rectangle codeR, out Rectangle btnR)
        {
            int cx = SidebarW + 28;
            int cw = w - SidebarW - 56;
            int leftW = cw * 57 / 100;
            if (leftW < 440) leftW = 440;
            if (leftW > cw - 310) leftW = cw - 310;
            if (leftW < 380) leftW = cw;
            card = new Rectangle(cx, 136, leftW, 396);
            idR = new Rectangle(card.X + 30, card.Y + 112, card.Width - 60, 48);
            codeR = new Rectangle(card.X + 30, card.Y + 198, card.Width - 60, 48);
            btnR = new Rectangle(card.X + 30, card.Y + 274, card.Width - 60, 48);
        }

        private void AllDevicesLayout(int w, int h, out Rectangle addCard, out Rectangle listCard, out Rectangle fidR, out Rectangle fnoteR, out Rectangle favBtnR)
        {
            int cx = SidebarW + 28;
            int cw = w - SidebarW - 56;
            addCard = new Rectangle(cx, 136, cw, 148);
            int fidW = 260;
            int btnW = 116;
            int noteW = addCard.Width - 60 - fidW - 24 - btnW;
            if (noteW < 180)
            {
                fidW = Math.Max(170, fidW - (180 - noteW));
                noteW = Math.Max(150, addCard.Width - 60 - fidW - 24 - btnW);
            }
            fidR = new Rectangle(addCard.X + 30, addCard.Y + 86, fidW, 44);
            fnoteR = new Rectangle(fidR.Right + 12, fidR.Y, noteW, 44);
            favBtnR = new Rectangle(fnoteR.Right + 12, fidR.Y, btnW, 44);
            int listTop = addCard.Bottom + 20;
            listCard = new Rectangle(cx, listTop, cw, Math.Max(240, h - 48 - listTop));
        }

        // ---------------- Fonts / text ----------------
        private Font GetFont(string family, float pt, FontStyle style)
        {
            string key = family + "|" + pt.ToString("0.##") + "|" + (int)style;
            Font f;
            if (fonts.TryGetValue(key, out f)) return f;
            try { f = new Font(family, pt, style, GraphicsUnit.Point); }
            catch { f = new Font("Arial", pt, style, GraphicsUnit.Point); }
            fonts[key] = f;
            return f;
        }

        private Font UiFont(float pt, bool bold)
        {
            return GetFont(uiFamily, pt, bold ? FontStyle.Bold : FontStyle.Regular);
        }

        private Font NumFont(float pt, bool bold)
        {
            return GetFont(numFamily, pt, bold ? FontStyle.Bold : FontStyle.Regular);
        }

        private Font IconFont(float pt)
        {
            return GetFont("Segoe MDL2 Assets", pt, FontStyle.Regular);
        }

        private void DrawStr(Graphics g, string text, Font font, RectangleF rect, Color color)
        {
            DrawStr(g, text, font, rect, color, StringAlignment.Near, StringAlignment.Center, false);
        }

        private void DrawStr(Graphics g, string text, Font font, RectangleF rect, Color color, StringAlignment hAlign, StringAlignment vAlign, bool ellipsis)
        {
            if (string.IsNullOrEmpty(text) || rect.Width < 1 || rect.Height < 1) return;
            if (settingsClipping)
            {
                RectangleF inter = RectangleF.Intersect(rect, settingsClipRect);
                if (inter.Width <= 0.5f || inter.Height <= 0.5f) return;
                bool clipped = inter.Y > rect.Y + 0.5f || inter.Bottom < rect.Bottom - 0.5f || inter.X > rect.X + 0.5f || inter.Right < rect.Right - 0.5f;
                if (clipped)
                {
                    using (SolidBrush tb = new SolidBrush(color))
                    using (StringFormat sf = new StringFormat())
                    {
                        sf.Alignment = hAlign;
                        sf.LineAlignment = vAlign;
                        sf.FormatFlags = StringFormatFlags.NoWrap;
                        if (ellipsis) sf.Trimming = StringTrimming.EllipsisCharacter;
                        g.DrawString(text, font, tb, rect, sf);
                    }
                    return;
                }
            }
            Rectangle r = Rectangle.Round(rect);
            if (r.Width < 1 || r.Height < 1) return;
            TextFormatFlags tf = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
            if (hAlign == StringAlignment.Center) tf |= TextFormatFlags.HorizontalCenter;
            else if (hAlign == StringAlignment.Far) tf |= TextFormatFlags.Right;
            if (vAlign == StringAlignment.Center) tf |= TextFormatFlags.VerticalCenter;
            else if (vAlign == StringAlignment.Far) tf |= TextFormatFlags.Bottom;
            if (ellipsis) tf |= TextFormatFlags.EndEllipsis;
            TextRenderer.DrawText(g, text, font, r, color, tf);
        }

        private float TextW(Graphics g, string text, Font font)
        {
            if (string.IsNullOrEmpty(text)) return 0f;
            return TextRenderer.MeasureText(g, text, font, new Size(10000, 1000), TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix).Width;
        }

        private float TextW(string text, Font font)
        {
            if (string.IsNullOrEmpty(text)) return 0f;
            using (Graphics g = Graphics.FromHwnd(IntPtr.Zero))
                return TextRenderer.MeasureText(g, text, font, new Size(10000, 1000), TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix).Width;
        }

        private void Glyph(Graphics g, string glyph, Font font, RectangleF rect, Color color, StringAlignment hAlign, StringAlignment vAlign)
        {
            DrawStr(g, glyph, font, rect, color, hAlign, vAlign, false);
        }

        // ---------------- Geometry helpers ----------------
        private static GraphicsPath RoundRectPath(RectangleF r, float rad)
        {
            float max = Math.Min(r.Width, r.Height) / 2f;
            if (rad > max) rad = max;
            float d = rad * 2f;
            GraphicsPath p = new GraphicsPath();
            if (r.Width <= 0 || r.Height <= 0) return p;
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        private void FillRound(Graphics g, RectangleF r, float rad, Color color)
        {
            if (r.Width <= 0 || r.Height <= 0) return;
            using (GraphicsPath p = RoundRectPath(r, rad))
            using (SolidBrush b = new SolidBrush(color))
            {
                g.FillPath(b, p);
            }
        }

        private void StrokeRound(Graphics g, RectangleF r, float rad, Color color, float width)
        {
            if (r.Width <= 0 || r.Height <= 0) return;
            using (GraphicsPath p = RoundRectPath(r, rad))
            using (Pen pen = new Pen(color, width))
            {
                pen.Alignment = PenAlignment.Center;
                g.DrawPath(pen, p);
            }
        }

        private void DrawCard(Graphics g, RectangleF r, float rad)
        {
            if (r.Width <= 0 || r.Height <= 0) return;
            // Fluent soft elevation: two subtle layers instead of a heavy shadow.
            if (!dark)
            {
                FillRound(g, new RectangleF(r.X, r.Y + 2.5f, r.Width, r.Height), rad, Color.FromArgb(8, 24, 58, 120));
                FillRound(g, new RectangleF(r.X, r.Y + 1f, r.Width, r.Height), rad, Color.FromArgb(7, 24, 58, 120));
            }
            else
            {
                FillRound(g, new RectangleF(r.X, r.Y + 2, r.Width, r.Height), rad, Color.FromArgb(46, 0, 0, 0));
            }
            FillRound(g, r, rad, BgCard);
            StrokeRound(g, new RectangleF(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f), rad, Border, 1f);
        }

        private void AddHit(RectangleF r, string key, string tip, Action click)
        {
            if (dialogMode != 0 && !paintingDialog) return;
            if (settingsClipping)
            {
                RectangleF vis = RectangleF.Intersect(r, settingsClipRect);
                if (vis.Width <= 1f || vis.Height <= 1f) return;
                r = vis;
            }
            HitRegion h = new HitRegion();
            h.Key = key;
            h.Rect = r;
            h.Tip = tip;
            h.Click = click;
            hits.Add(h);
        }

        private bool IsHover(string key)
        {
            return hoverKey == key;
        }

        // ---------------- Reusable controls ----------------
        private void DrawSwitch(Graphics g, RectangleF r, bool on)
        {
            Color track = on ? Accent : (dark ? Color.FromArgb(48, 62, 84) : Color.FromArgb(207, 217, 231));
            FillRound(g, r, r.Height / 2f, track);
            if (on) StrokeRound(g, new RectangleF(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f), r.Height / 2f, Color.FromArgb(40, 0, 0, 0), 1f);
            float d = r.Height - 6f;
            float x = on ? r.Right - 3f - d : r.X + 3f;
            using (SolidBrush shadow = new SolidBrush(Color.FromArgb(38, 0, 0, 0)))
                g.FillEllipse(shadow, x - 0.3f, r.Y + 3.9f, d + 0.6f, d);
            using (SolidBrush knob = new SolidBrush(Color.White))
                g.FillEllipse(knob, x, r.Y + 3f, d, d);
        }

        // style: 0 primary, 1 secondary (soft), 2 outline, 3 danger
        private void Button(Graphics g, RectangleF r, string label, int style, string key, bool enabled, string tip, Action onClick)
        {
            bool hov = enabled && IsHover(key);
            bool down = enabled && pressedKey == key;
            float rad = r.Height >= 46 ? 10f : 8f;
            Color bg, fg, bd;
            if (style == 0)
            {
                bg = enabled ? (down ? AccentPressed : (hov ? AccentHover : Accent)) : (dark ? Color.FromArgb(33, 45, 64) : Color.FromArgb(213, 225, 242));
                fg = enabled ? Color.White : (dark ? Color.FromArgb(92, 108, 134) : Color.FromArgb(154, 169, 191));
                bd = enabled ? bg : (dark ? Color.FromArgb(40, 53, 74) : Color.FromArgb(213, 225, 242));
            }
            else if (style == 1)
            {
                bg = down ? (dark ? Color.FromArgb(33, 55, 93) : Color.FromArgb(215, 232, 255)) : (hov ? (dark ? Color.FromArgb(31, 52, 88) : Color.FromArgb(226, 239, 255)) : AccentSoft);
                fg = enabled ? Accent : TextMuted;
                bd = AccentBorder;
            }
            else if (style == 3)
            {
                bg = hov ? DangerSoft : BgCard;
                fg = enabled ? Danger : TextMuted;
                bd = hov ? Danger : Border;
            }
            else
            {
                bg = down ? (dark ? Color.FromArgb(34, 48, 69) : Color.FromArgb(233, 240, 250)) : (hov ? Hover : BgCard);
                fg = enabled ? TextPrimary : TextMuted;
                bd = hov ? (dark ? Color.FromArgb(60, 78, 106) : Color.FromArgb(213, 224, 239)) : Border;
            }
            FillRound(g, r, rad, bg);
            StrokeRound(g, new RectangleF(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f), rad, bd, 1f);
            bool bold = style == 0 || r.Height >= 42;
            DrawStr(g, label, UiFont(r.Height >= 44 ? 9.8f : 9.0f, bold), r, fg, StringAlignment.Center, StringAlignment.Center, true);
            if (enabled && onClick != null) AddHit(r, key, tip, onClick);
        }

        private void EyeButton(Graphics g, RectangleF r, bool open, string key, string tip, Action onClick)
        {
            bool hov = IsHover(key);
            if (hov) FillRound(g, r, 8f, Hover);
            Color c = hov ? Accent : TextSecondary;
            float cx = r.X + r.Width / 2f;
            float cy = r.Y + r.Height / 2f;
            using (Pen p = new Pen(c, 1.65f))
            {
                p.StartCap = LineCap.Round;
                p.EndCap = LineCap.Round;
                using (GraphicsPath path = new GraphicsPath())
                {
                    path.AddBezier(cx - 8f, cy, cx - 4f, cy - 6.5f, cx + 4f, cy - 6.5f, cx + 8f, cy);
                    path.AddBezier(cx + 8f, cy, cx + 4f, cy + 6.5f, cx - 4f, cy + 6.5f, cx - 8f, cy);
                    g.DrawPath(p, path);
                }
                g.DrawEllipse(p, cx - 3f, cy - 3f, 6f, 6f);
                if (!open) g.DrawLine(p, cx - 7f, cy + 7f, cx + 7f, cy - 7f);
            }
            if (onClick != null) AddHit(r, key, tip, onClick);
        }

        private void IconButton(Graphics g, RectangleF r, string glyph, float glyphPt, string key, string tip, Action onClick)
        {
            bool hov = IsHover(key);
            if (hov) FillRound(g, r, 8f, Hover);
            Glyph(g, glyph, IconFont(glyphPt), r, hov ? Accent : TextSecondary, StringAlignment.Center, StringAlignment.Center);
            if (onClick != null) AddHit(r, key, tip, onClick);
        }

        private void DrawInputFrame(Graphics g, InputBox ib)
        {
            bool focused = focusedKey == ib.Key;
            FillRound(g, ib.Rect, 9f, BgInput);
            if (focused)
            {
                StrokeRound(g, new RectangleF(ib.Rect.X - 1f, ib.Rect.Y - 1f, ib.Rect.Width + 2f, ib.Rect.Height + 2f), 10f, Color.FromArgb(dark ? 70 : 48, Accent), 2.5f);
                StrokeRound(g, new RectangleF(ib.Rect.X + 0.5f, ib.Rect.Y + 0.5f, ib.Rect.Width - 1f, ib.Rect.Height - 1f), 9f, Accent, 1.4f);
            }
            else
            {
                StrokeRound(g, new RectangleF(ib.Rect.X + 0.5f, ib.Rect.Y + 0.5f, ib.Rect.Width - 1f, ib.Rect.Height - 1f), 9f, Border, 1f);
            }
        }

        private void DrawSpinner(Graphics g, PointF center, float size, Color color, float angle)
        {
            using (Pen p = new Pen(color, 2.2f))
            {
                p.StartCap = LineCap.Round;
                p.EndCap = LineCap.Round;
                RectangleF r = new RectangleF(center.X - size / 2f, center.Y - size / 2f, size, size);
                g.DrawArc(p, r, angle, 255f);
            }
        }

        private void DrawLogoSquare(Graphics g, RectangleF r)
        {
            using (GraphicsPath path = RoundRectPath(r, r.Width * 0.27f))
            {
                using (LinearGradientBrush lb = new LinearGradientBrush(new RectangleF(r.X, r.Y, r.Width, r.Height), Color.FromArgb(31, 106, 240), Color.FromArgb(62, 173, 255), 45f))
                    g.FillPath(lb, path);
            }
            float x = r.X, y = r.Y, s = r.Width;
            using (Pen wp = new Pen(Color.FromArgb(245, 255, 255, 255), Math.Max(1.4f, s * 0.062f)))
            {
                wp.LineJoin = LineJoin.Round;
                RectangleF screen = new RectangleF(x + s * 0.17f, y + s * 0.23f, s * 0.52f, s * 0.36f);
                using (GraphicsPath sp = RoundRectPath(screen, s * 0.075f)) g.DrawPath(wp, sp);
                g.DrawLine(wp, x + s * 0.41f, y + s * 0.60f, x + s * 0.41f, y + s * 0.70f);
                g.DrawLine(wp, x + s * 0.31f, y + s * 0.71f, x + s * 0.51f, y + s * 0.71f);
            }
            RectangleF front = new RectangleF(x + s * 0.53f, y + s * 0.42f, s * 0.30f, s * 0.37f);
            using (GraphicsPath fp = RoundRectPath(front, s * 0.075f))
            {
                using (SolidBrush fb = new SolidBrush(Color.FromArgb(40, 120, 245))) g.FillPath(fb, fp);
                using (Pen wp2 = new Pen(Color.FromArgb(245, 255, 255, 255), Math.Max(1.4f, s * 0.06f))) { wp2.LineJoin = LineJoin.Round; g.DrawPath(wp2, fp); }
            }
        }

        private void DrawQuadIcon(Graphics g, RectangleF r, Color c)
        {
            float s = 6.2f;
            float gap = 3.6f;
            float total = s * 2 + gap;
            float x = r.X + (r.Width - total) / 2f;
            float y = r.Y + (r.Height - total) / 2f;
            FillRound(g, new RectangleF(x, y, s, s), 2f, c);
            FillRound(g, new RectangleF(x + s + gap, y, s, s), 2f, c);
            FillRound(g, new RectangleF(x, y + s + gap, s, s), 2f, c);
            FillRound(g, new RectangleF(x + s + gap, y + s + gap, s, s), 2f, c);
        }

        private void DrawLineIcon(Graphics g, string kind, RectangleF r, Color c)
        {
            // Compact Lucide-style line icons drawn with strokes.
            float cx = r.X + r.Width / 2f;
            float cy = r.Y + r.Height / 2f;
            using (Pen p = new Pen(c, 1.65f))
            {
                p.StartCap = LineCap.Round;
                p.EndCap = LineCap.Round;
                p.LineJoin = LineJoin.Round;
                if (kind == "monitor")
                {
                    RectangleF sc = new RectangleF(cx - 8, cy - 7, 16, 11);
                    using (GraphicsPath sp = RoundRectPath(sc, 2f)) g.DrawPath(p, sp);
                    g.DrawLine(p, cx - 4, cy + 7.5f, cx + 4, cy + 7.5f);
                    g.DrawLine(p, cx, cy + 4, cx, cy + 7.5f);
                }
                else if (kind == "settings")
                {
                    g.DrawEllipse(p, cx - 3, cy - 3, 6, 6);
                    g.DrawEllipse(p, cx - 7, cy - 7, 14, 14);
                    for (int i = 0; i < 8; i++)
                    {
                        double a = i * Math.PI / 4;
                        g.DrawLine(p, cx + (float)Math.Cos(a) * 7.2f, cy + (float)Math.Sin(a) * 7.2f, cx + (float)Math.Cos(a) * 9f, cy + (float)Math.Sin(a) * 9f);
                    }
                }
                else if (kind == "link")
                {
                    g.DrawLine(p, cx - 2, cy - 5, cx - 7, cy - 5);
                    g.DrawLine(p, cx - 7, cy - 5, cx - 7, cy + 1);
                    g.DrawLine(p, cx - 7, cy + 1, cx - 2, cy + 1);
                    g.DrawLine(p, cx + 2, cy + 5, cx + 7, cy + 5);
                    g.DrawLine(p, cx + 7, cy + 5, cx + 7, cy - 1);
                    g.DrawLine(p, cx + 7, cy - 1, cx + 2, cy - 1);
                    g.DrawLine(p, cx - 3, cy + 4, cx + 3, cy - 4);
                }
                else if (kind == "shield")
                {
                    g.DrawPolygon(p, new PointF[] { new PointF(cx, cy - 8), new PointF(cx + 7, cy - 5), new PointF(cx + 7, cy + 1), new PointF(cx, cy + 8), new PointF(cx - 7, cy + 1), new PointF(cx - 7, cy - 5) });
                    g.DrawLines(p, new PointF[] { new PointF(cx - 3, cy), new PointF(cx - 0.5f, cy + 2.5f), new PointF(cx + 3.5f, cy - 2.5f) });
                }
                else if (kind == "plus")
                {
                    g.DrawLine(p, cx - 7, cy, cx + 7, cy);
                    g.DrawLine(p, cx, cy - 7, cx, cy + 7);
                }
                else if (kind == "arrow")
                {
                    g.DrawLine(p, cx - 6, cy, cx + 6, cy);
                    g.DrawLine(p, cx + 2, cy - 4, cx + 6, cy);
                    g.DrawLine(p, cx + 2, cy + 4, cx + 6, cy);
                }
                else if (kind == "copy")
                {
                    g.DrawRectangle(p, cx - 6, cy - 4, 8, 9);
                    g.DrawRectangle(p, cx - 2, cy - 7, 8, 9);
                }
            }
        }

        // ---------------- Paint shell ----------------
        protected override void OnPaint(PaintEventArgs e)
        {
            hits.Clear();
            base.OnPaint(e);
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.TextRenderingHint = TextRenderingHint.ClearTypeGridFit;
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            int w = ClientSize.Width;
            int h = ClientSize.Height;
            PaintBackground(g, w, h);
            PaintSidebar(g, w, h);
            PaintTopBar(g, w, h);
            RenderPage(g, w, h);
            PaintFooter(g, w, h);
            PaintToast(g, w, h);
            if (ctxMenuOpen && dialogMode == 0) PaintDeviceContextMenu(g, w, h);
            if (dialogMode != 0) PaintDialog(g, w, h);
            PaintTooltip(g, w, h);
            Color edge = dark ? Color.FromArgb(43, 57, 80) : Color.FromArgb(222, 231, 242);
            if (WindowState == FormWindowState.Normal && Environment.OSVersion.Version.Build < 22000)
            {
                StrokeRound(g, new RectangleF(0.5f, 0.5f, w - 1f, h - 1f), 8f, edge, 1f);
            }
            else
            {
                using (Pen pen = new Pen(edge, 1f))
                {
                    g.DrawRectangle(pen, 0, 0, w - 1, h - 1);
                }
            }
        }

        private void PaintBackground(Graphics g, int w, int h)
        {
            using (SolidBrush b = new SolidBrush(BgMain))
                g.FillRectangle(b, SidebarW, 0, w - SidebarW, h);
            if (!dark)
            {
                using (LinearGradientBrush glow = new LinearGradientBrush(new Rectangle(SidebarW, 0, w - SidebarW, 380), Color.FromArgb(30, 220, 235, 255), Color.FromArgb(0, 220, 235, 255), LinearGradientMode.Vertical))
                    g.FillRectangle(glow, SidebarW, 0, w - SidebarW, 380);
            }
            else
            {
                using (LinearGradientBrush glow = new LinearGradientBrush(new Rectangle(SidebarW, 0, w - SidebarW, 380), Color.FromArgb(22, 48, 100, 220), Color.FromArgb(0, 48, 100, 220), LinearGradientMode.Vertical))
                    g.FillRectangle(glow, SidebarW, 0, w - SidebarW, 380);
            }
        }

        // ---------------- Sidebar (Fluent + Linear) ----------------
        private void PaintSidebar(Graphics g, int w, int h)
        {
            using (SolidBrush sb = new SolidBrush(BgSidebar))
                g.FillRectangle(sb, 0, 0, SidebarW, h);
            using (Pen bp = new Pen(Border, 1f))
                g.DrawLine(bp, SidebarW - 0.5f, 0, SidebarW - 0.5f, h);

            // Brand area 60px
            DrawLogoSquare(g, new RectangleF(16, 14, 32, 32));
            DrawStr(g, "CrossDesk", UiFont(12.4f, true), new RectangleF(56, 10, 132, 24), TextPrimary);
            float brandW = TextW(g, "CrossDesk", UiFont(12.4f, true));
            RectangleF tag = new RectangleF(56 + brandW + 5, 16, 34, 15);
            FillRound(g, tag, 7.5f, AccentSoft);
            DrawStr(g, "远程", UiFont(7.0f, true), tag, Accent, StringAlignment.Center, StringAlignment.Center, false);
            DrawStr(g, "安全 · 自托管远程协助", UiFont(7.4f, false), new RectangleF(56, 31, 150, 15), TextMuted);

            // Local status card 204x76
            RectangleF hero = new RectangleF(12, 64, SidebarW - 24, 76);
            bool onlineHero = allowAssist && engineState == "online";
            Color heroA, heroB;
            if (onlineHero) { heroA = Color.FromArgb(36, 114, 246); heroB = Color.FromArgb(63, 157, 255); }
            else if (allowAssist) { heroA = Color.FromArgb(62, 120, 228); heroB = Color.FromArgb(100, 158, 248); }
            else { heroA = dark ? Color.FromArgb(48, 60, 82) : Color.FromArgb(132, 146, 168); heroB = dark ? Color.FromArgb(64, 79, 105) : Color.FromArgb(163, 176, 196); }
            using (GraphicsPath hp = RoundRectPath(hero, 12f))
            {
                using (LinearGradientBrush lb = new LinearGradientBrush(new RectangleF(hero.X, hero.Y, hero.Width, hero.Height), heroA, heroB, 18f))
                    g.FillPath(lb, hp);
                GraphicsState hs = g.Save();
                g.SetClip(hp);
                using (Pen ep = new Pen(Color.FromArgb(22, 255, 255, 255), 1.1f))
                {
                    g.DrawEllipse(ep, hero.Right - 54, hero.Y - 46, 106, 106);
                    g.DrawEllipse(ep, hero.Right - 32, hero.Y - 24, 62, 62);
                }
                using (SolidBrush glow = new SolidBrush(Color.FromArgb(20, 255, 255, 255)))
                    g.FillEllipse(glow, hero.X - 18, hero.Bottom - 34, 108, 66);
                g.Restore(hs);
            }
            // status dot
            FillRound(g, new RectangleF(hero.X + 13, hero.Y + 15, 20, 20), 10f, Color.FromArgb(46, 255, 255, 255));
            using (SolidBrush sd = new SolidBrush(onlineHero ? Color.White : Color.FromArgb(230, 255, 255, 255)))
                g.FillEllipse(sd, hero.X + 20, hero.Y + 22, 6, 6);
            string heroTitle = onlineHero ? "本机可被协助" : (allowAssist ? "本机正在上线" : "远程协助已暂停");
            string heroSub = onlineHero ? "在线等待连接 · 查看本机 ID" : (allowAssist ? "正在连接协助服务器…" : "点击查看本机设备信息");
            DrawStr(g, heroTitle, UiFont(10.8f, true), new RectangleF(hero.X + 40, hero.Y + 11, hero.Width - 64, 24), Color.White);
            DrawStr(g, heroSub, UiFont(7.3f, false), new RectangleF(hero.X + 14, hero.Y + 41, hero.Width - 28, 22),
                Color.FromArgb(226, 242, 252, 255), StringAlignment.Near, StringAlignment.Center, true);
            using (Pen ap = new Pen(Color.FromArgb(225, 255, 255, 255), 1.5f))
            {
                ap.StartCap = LineCap.Round;
                ap.EndCap = LineCap.Round;
                float ax = hero.Right - 23, ay = hero.Y + 15;
                g.DrawLine(ap, ax, ay + 5, ax + 5, ay);
                g.DrawLines(ap, new PointF[] { new PointF(ax + 1, ay), new PointF(ax + 5, ay), new PointF(ax + 5, ay + 4) });
            }
            AddHit(hero, "side_hero", "打开本机协助，查看设备 ID 和验证码", delegate { GoPage(3); });

            // My devices header
            RectangleF headR = new RectangleF(10, 154, SidebarW - 20, 28);
            if (IsHover("side_toggle_devices")) FillRound(g, headR, 8f, Hover);
            DrawStr(g, "我的设备", UiFont(8.6f, true), new RectangleF(18, 154, 90, 28), TextPrimary);
            List<SidebarDevice> devs = GetSidebarDevices();
            string countLabel = devs.Count + " 台";
            DrawStr(g, countLabel, UiFont(7.8f, false), new RectangleF(SidebarW - 76, 154, 42, 28), TextMuted, StringAlignment.Far, StringAlignment.Center, false);
            Glyph(g, devicesCollapsed ? "\uE70E" : "\uE70D", IconFont(7.2f), new RectangleF(SidebarW - 32, 154, 18, 28), TextMuted, StringAlignment.Center, StringAlignment.Center);
            AddHit(headR, "side_toggle_devices", devicesCollapsed ? "展开我的设备" : "折叠我的设备", delegate
            {
                devicesCollapsed = !devicesCollapsed;
                Invalidate();
            });

            int listY = 186;
            int settingsH = 44;
            int settingsY = h - settingsH - 10;
            int accountY = settingsY - 46;
            int dividerY = accountY - 8;
            int groupBottom = dividerY - 10;
            int maxGroupTop = groupBottom - 112;
            int listBottom = maxGroupTop - 12;
            int allRowY;
            if (!devicesCollapsed)
            {
                int rowH = 40;
                int reserveAll = 40;
                int maxRows = Math.Max(1, (listBottom - listY - reserveAll) / rowH);
                if (devs.Count == 0)
                {
                    DrawStr(g, "还没有设备 · 连接后自动出现", UiFont(7.8f, false), new RectangleF(18, listY, SidebarW - 32, 38), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
                    allRowY = listY + 40;
                }
                else
                {
                    int count = Math.Min(devs.Count, maxRows);
                    for (int i = 0; i < count; i++)
                    {
                        SidebarDevice d = devs[i];
                        RectangleF row = new RectangleF(10, listY + i * rowH, SidebarW - 20, 38);
                        bool sel = d.Id == selectedRecentId && page == 0;
                        string idCopy = d.Id;
                        DrawSidebarDeviceRow(g, row, d, sel, "side_dev_" + i, delegate { SelectDevice(idCopy); });
                    }
                    allRowY = listY + count * rowH;
                }
            }
            else
            {
                allRowY = listY;
            }

            RectangleF allR = new RectangleF(10, allRowY, SidebarW - 20, 38);
            bool allActive = page == 2;
            if (allActive) FillRound(g, allR, 8f, BgSidebarActive);
            else if (IsHover("side_all")) FillRound(g, allR, 8f, Hover);
            if (allActive) FillRound(g, new RectangleF(allR.X + 0.5f, allR.Y + 9, 3, allR.Height - 18), 1.5f, Accent);
            DrawQuadIcon(g, new RectangleF(allR.X + 14, allR.Y + 11, 17, 16), allActive ? Accent : TextSecondary);
            DrawStr(g, "全部设备", UiFont(8.9f, allActive), new RectangleF(allR.X + 42, allR.Y, 110, allR.Height), allActive ? Accent : TextPrimary);
            DrawStr(g, devs.Count.ToString(), UiFont(7.8f, false), new RectangleF(allR.Right - 36, allR.Y, 26, allR.Height), TextMuted, StringAlignment.Far, StringAlignment.Center, false);
            AddHit(allR, "side_all", "查看并管理全部设备", delegate { GoPage(2); });

            int groupTop = Math.Min(maxGroupTop, allRowY + 38 + 22);
            DrawStr(g, "远程协助", UiFont(7.8f, true), new RectangleF(18, groupTop, 130, 22), TextMuted);
            SidebarNavRow(g, new RectangleF(10, groupTop + 24, SidebarW - 20, 40), "\uE7F4", "连接设备", page == 1, "side_connect", "输入设备 ID 和验证码连接伙伴电脑", delegate { GoPage(1); });
            SidebarNavRow(g, new RectangleF(10, groupTop + 64, SidebarW - 20, 40), "\uE72E", "本机协助", page == 3, "side_local", "查看本机 ID 和验证码，接受远程协助", delegate { GoPage(3); });

            using (Pen dp = new Pen(Divider, 1f))
                g.DrawLine(dp, 14, dividerY, SidebarW - 14, dividerY);

            RectangleF acctR = new RectangleF(10, accountY, SidebarW - 20, 40);
            bool acctHover = IsHover("side_account");
            bool acctLogged = AccountLoggedIn();
            if (acctHover) FillRound(g, acctR, 8f, Hover);
            RectangleF acctAv = new RectangleF(acctR.X + 8, acctR.Y + 7, 26, 26);
            FillRound(g, acctAv, 13f, acctLogged ? Accent : (dark ? Color.FromArgb(35, 48, 70) : Color.FromArgb(226, 234, 247)));
            Glyph(g, "\uE77B", IconFont(9.4f), acctAv, acctLogged ? Color.White : TextSecondary, StringAlignment.Center, StringAlignment.Center);
            if (acctLogged)
            {
                using (SolidBrush ring = new SolidBrush(BgSidebar)) g.FillEllipse(ring, acctAv.Right - 8, acctAv.Bottom - 8, 10, 10);
                using (SolidBrush dot = new SolidBrush(Success)) g.FillEllipse(dot, acctAv.Right - 6, acctAv.Bottom - 6, 6, 6);
            }
            DrawStr(g, acctLogged ? settings.AccountUser : "登录账户", UiFont(8.8f, acctLogged), new RectangleF(acctR.X + 41, acctR.Y + 3, acctR.Width - 47, 18), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, acctLogged ? "同账户免密远控" : "同账户设备免验证码", UiFont(7.3f, false), new RectangleF(acctR.X + 41, acctR.Y + 21, acctR.Width - 47, 15), acctLogged ? Success : TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            AddHit(acctR, "side_account", acctLogged ? "账户中心：" + settings.AccountUser : "登录账户，开启同账户免密远控", delegate { OpenAccountDialog(); });

            SidebarNavRow(g, new RectangleF(10, settingsY, SidebarW - 20, 40), "\uE713", "设置", page == 4, "side_settings", "外观、远程协助与版本更新", delegate { GoPage(4); });
        }

        private void SidebarNavRow(Graphics g, RectangleF r, string glyph, string label, bool active, string key, string tip, Action onClick)
        {
            bool hov = IsHover(key);
            if (active)
            {
                FillRound(g, r, 8f, BgSidebarActive);
                FillRound(g, new RectangleF(r.X + 0.5f, r.Y + 10, 3, r.Height - 20), 1.5f, Accent);
            }
            else if (hov)
            {
                FillRound(g, r, 8f, Hover);
            }
            Color col = active ? Accent : (hov ? TextPrimary : TextSecondary);
            Glyph(g, glyph, IconFont(10.8f), new RectangleF(r.X + 10, r.Y, 30, r.Height), col, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, label, UiFont(8.9f, active), new RectangleF(r.X + 44, r.Y, r.Width - 50, r.Height), col);
            AddHit(r, key, tip, onClick);
        }

        private void DrawSidebarDeviceRow(Graphics g, RectangleF row, SidebarDevice d, bool sel, string key, Action onClick)
        {
            bool hov = IsHover(key);
            if (sel)
            {
                FillRound(g, row, 8f, BgSidebarActive);
                FillRound(g, new RectangleF(row.X + 0.5f, row.Y + 9, 3, row.Height - 18), 1.5f, Accent);
            }
            else if (hov)
            {
                FillRound(g, row, 8f, Hover);
            }
            // online dot larger and better aligned
            Color dotColor = d.Online ? Success : (dark ? Color.FromArgb(150, 166, 188) : Color.FromArgb(130, 148, 168));
            using (SolidBrush halo = new SolidBrush(Color.FromArgb(d.Online ? (dark ? 44 : 38) : (dark ? 30 : 28), dotColor)))
                g.FillEllipse(halo, row.X + 10, row.Y + 14, 12, 12);
            using (SolidBrush dot = new SolidBrush(dotColor))
                g.FillEllipse(dot, row.X + 13, row.Y + 17, 6, 6);
            RectangleF ic = new RectangleF(row.X + 27, row.Y + 7, 26, 26);
            using (GraphicsPath tp = RoundRectPath(ic, 8f))
            using (LinearGradientBrush tb = new LinearGradientBrush(new RectangleF(ic.X, ic.Y, ic.Width, ic.Height), Color.FromArgb(255, 66, 145, 255), Color.FromArgb(255, 40, 116, 244), 90f))
                g.FillPath(tb, tp);
            DrawLineIcon(g, "monitor", ic, Color.White);
            DrawStr(g, d.Name, UiFont(9.1f, sel), new RectangleF(row.X + 61, row.Y + 3, row.Width - 66, 19), sel ? Accent : (d.Online ? TextPrimary : TextSecondary), StringAlignment.Near, StringAlignment.Center, true);
            string sub;
            if (!d.Online) sub = d.Favorite ? "常用 · 离线" : "同账户 · 离线";
            else if (d.Favorite) sub = "常用 · 在线";
            else if (d.AccountSynced) sub = "同账户 · 在线";
            else sub = "在线 · 可连接";
            DrawStr(g, sub, UiFont(7.2f, false), new RectangleF(row.X + 61, row.Y + 20, row.Width - 66, 14), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            AddHit(row, key, "查看设备 " + FormatId(d.Id), onClick);
        }

        // ---------------- Top bar ----------------
        private void PaintTopBar(Graphics g, int w, int h)
        {
            // Unified segmented theme pill 112x36
            RectangleF seg = new RectangleF(w - 290, 9, 112, 36);
            FillRound(g, seg, 18f, BgInput);
            StrokeRound(g, new RectangleF(seg.X + 0.5f, seg.Y + 0.5f, seg.Width - 1f, seg.Height - 1f), 18f, Border, 1f);
            RectangleF segLight = new RectangleF(seg.X + 3, seg.Y + 3, 52, 30);
            RectangleF segDark = new RectangleF(seg.X + 57, seg.Y + 3, 52, 30);
            if (!dark)
            {
                FillRound(g, new RectangleF(segLight.X, segLight.Y + 1, segLight.Width, segLight.Height), 15f, Color.FromArgb(30, 30, 70, 130));
                FillRound(g, segLight, 15f, BgCard);
            }
            else
            {
                FillRound(g, new RectangleF(segDark.X, segDark.Y + 1, segDark.Width, segDark.Height), 15f, Color.FromArgb(50, 0, 0, 0));
                FillRound(g, segDark, 15f, Color.FromArgb(30, 45, 68));
            }
            DrawSegItem(g, segLight, "\uE706", "白天", !dark, "seg_light", "切换到浅色皮肤", delegate { SetTheme(false); });
            DrawSegItem(g, segDark, "\uE708", "黑夜", dark, "seg_dark", "切换到深色皮肤", delegate { SetTheme(true); });

            using (Pen dp = new Pen(Border, 1f))
                g.DrawLine(dp, w - 150, 18, w - 150, 38);

            RectangleF minR = new RectangleF(w - 140, 10, 44, 36);
            RectangleF maxR = new RectangleF(w - 96, 10, 44, 36);
            RectangleF closeR = new RectangleF(w - 52, 10, 44, 36);
            DrawWindowButton(g, minR, "min", "win_min", "最小化", delegate { WindowState = FormWindowState.Minimized; });
            DrawWindowButton(g, maxR, "max", "win_max", WindowState == FormWindowState.Maximized ? "还原" : "最大化", delegate { ToggleMaximize(); });
            DrawWindowButton(g, closeR, "close", "win_close", "关闭", delegate { HandleCloseRequest(); });
        }

        private void DrawSegItem(Graphics g, RectangleF r, string glyph, string label, bool selected, string key, string tip, Action onClick)
        {
            bool hov = IsHover(key);
            Color fg = selected ? Accent : (hov ? TextPrimary : TextSecondary);
            Font tf = UiFont(8.3f, selected);
            float tw = TextW(g, label, tf);
            float gw = 13f;
            float total = gw + 4f + tw;
            float sx = r.X + (r.Width - total) / 2f;
            float icx = sx + gw / 2f + 1f;
            float icy = r.Y + r.Height / 2f;
            if (glyph == "\uE706")
            {
                using (Pen p = new Pen(fg, 1.35f))
                {
                    p.StartCap = LineCap.Round;
                    p.EndCap = LineCap.Round;
                    g.DrawEllipse(p, icx - 3f, icy - 3f, 6f, 6f);
                    for (int i = 0; i < 8; i++)
                    {
                        double a = i * Math.PI / 4.0;
                        g.DrawLine(p, icx + (float)Math.Cos(a) * 5f, icy + (float)Math.Sin(a) * 5f, icx + (float)Math.Cos(a) * 6.8f, icy + (float)Math.Sin(a) * 6.8f);
                    }
                }
            }
            else
            {
                using (SolidBrush mb = new SolidBrush(fg))
                    g.FillEllipse(mb, icx - 5f, icy - 5f, 10f, 10f);
                using (SolidBrush hole = new SolidBrush(selected ? BgCard : BgInput))
                    g.FillEllipse(hole, icx, icy - 6.4f, 9.8f, 9.8f);
            }
            DrawStr(g, label, tf, new RectangleF(sx + gw + 4f, r.Y, tw + 4f, r.Height), fg);
            AddHit(r, key, tip, onClick);
        }

        private void DrawWindowButton(Graphics g, RectangleF r, string kind, string key, string tip, Action onClick)
        {
            bool hov = IsHover(key);
            if (hov)
            {
                if (kind == "close") FillRound(g, r, 8f, Color.FromArgb(232, 17, 35));
                else FillRound(g, r, 8f, Hover);
            }
            Color c = (kind == "close" && hov) ? Color.White : TextSecondary;
            float cx = r.X + r.Width / 2f;
            float cy = r.Y + r.Height / 2f;
            using (Pen p = new Pen(c, 1.35f))
            {
                p.StartCap = LineCap.Round;
                p.EndCap = LineCap.Round;
                if (kind == "min") g.DrawLine(p, cx - 5, cy, cx + 5, cy);
                else if (kind == "max")
                {
                    if (WindowState == FormWindowState.Maximized)
                    {
                        g.DrawRectangle(p, cx - 5, cy - 3.5f, 8, 8);
                        g.DrawLines(p, new PointF[] { new PointF(cx - 2.5f, cy - 5.5f), new PointF(cx + 5.5f, cy - 5.5f), new PointF(cx + 5.5f, cy + 2.5f) });
                    }
                    else g.DrawRectangle(p, cx - 5, cy - 5, 10, 10);
                }
                else
                {
                    g.DrawLine(p, cx - 5, cy - 5, cx + 5, cy + 5);
                    g.DrawLine(p, cx + 5, cy - 5, cx - 5, cy + 5);
                }
            }
            AddHit(r, key, tip, onClick);
        }

        // ---------------- Page dispatch ----------------
        private void RenderPage(Graphics g, int w, int h)
        {
            int cx = SidebarW + 28;
            int cw = w - SidebarW - 56;
            if (page == 0) RenderDeviceDetail(g, cx, cw, h);
            else if (page == 1) RenderConnect(g, cx, cw, h);
            else if (page == 2) RenderAllDevices(g, cx, cw, h);
            else if (page == 3) RenderLocalAssist(g, cx, cw, h);
            else RenderSettings(g, cx, cw, h);
        }

        private void DrawPageIntro(Graphics g, int cx, int cw, string title, string subtitle)
        {
            DrawStr(g, title, UiFont(15.5f, true), new RectangleF(cx, 68, cw, 34), TextPrimary);
            if (!string.IsNullOrEmpty(subtitle))
                DrawStr(g, subtitle, UiFont(8.8f, false), new RectangleF(cx, 102, cw, 20), TextSecondary);
        }

        private void DrawDashedRound(Graphics g, RectangleF r, float rad, Color color, float width)
        {
            using (GraphicsPath p = RoundRectPath(r, rad))
            using (Pen pen = new Pen(color, width))
            {
                pen.DashStyle = DashStyle.Dash;
                pen.DashPattern = new float[] { 4f, 3f };
                g.DrawPath(pen, p);
            }
        }

        // ---------------- Page 0: device detail ----------------
        private void RenderDeviceDetail(Graphics g, int cx, int cw, int h)
        {
            EnsureSelection();
            List<SidebarDevice> devs = GetSidebarDevices();
            SidebarDevice sel = null;
            for (int i = 0; i < devs.Count; i++)
            {
                if (devs[i].Id == selectedRecentId) { sel = devs[i]; break; }
            }
            if (sel == null)
            {
                RenderEmptyHome(g, cx, cw, h);
                return;
            }

            int headerY = 68;
            RectangleF menuR = new RectangleF(cx + cw - 36, headerY + 2, 36, 36);
            RectangleF onlinePill = new RectangleF(cx, headerY + 5, 62, 28);
            FillRound(g, onlinePill, 14f, sel.Online ? SuccessSoft : BgInput);
            using (SolidBrush dot = new SolidBrush(sel.Online ? Success : TextMuted))
                g.FillEllipse(dot, onlinePill.X + 11, onlinePill.Y + 10.5f, 7, 7);
            DrawStr(g, sel.Online ? "在线" : "离线", UiFont(8.2f, true), new RectangleF(onlinePill.X + 23, onlinePill.Y, 36, onlinePill.Height), sel.Online ? Success : TextMuted);

            float nameX = onlinePill.Right + 14;
            float nameMaxW = Math.Max(140, menuR.X - 12 - nameX);
            DrawStr(g, sel.Name, UiFont(14.2f, true), new RectangleF(nameX, headerY, nameMaxW, 38), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
            float nameW = Math.Min(TextW(g, sel.Name, UiFont(14.2f, true)), nameMaxW);
            string idLabel = FormatId(sel.Id);
            float idX = nameX + nameW + 12;
            bool genericName = sel.Name == "设备 " + idLabel;
            if (!genericName && idX + 112 < menuR.X)
            {
                FillRound(g, new RectangleF(idX, headerY + 9, 104, 24), 12f, BgInput);
                StrokeRound(g, new RectangleF(idX + 0.5f, headerY + 9.5f, 103, 23), 12f, Border, 1f);
                DrawStr(g, idLabel, NumFont(8.2f, false), new RectangleF(idX, headerY + 9, 104, 24), TextSecondary, StringAlignment.Center, StringAlignment.Center, false);
            }
            IconButton(g, menuR, "\uE712", 11.5f, "detail_menu", "更多操作", delegate
            {
                recentMenuOpen = !recentMenuOpen;
                Invalidate();
            });

            int previewTop = 120;
            int previewH = 344;
            if (h < 780) previewH = 320;
            RectangleF previewCard = new RectangleF(cx, previewTop, cw, previewH);
            RectangleF img = new RectangleF(previewCard.X, previewCard.Y, previewCard.Width, previewH - 56);
            DrawCard(g, previewCard, 14f);
            DrawMountainPreview(g, previewCard, img, sel.Id);

            // Small glass label at top-left of preview
            RectangleF badge = new RectangleF(img.X + 16, img.Y + 14, 108, 26);
            FillRound(g, badge, 13f, Color.FromArgb(96, 10, 24, 48));
            DrawLineIcon(g, "monitor", new RectangleF(badge.X + 7, badge.Y + 4, 18, 18), Color.White);
            DrawStr(g, "远程桌面预览", UiFont(7.7f, true), new RectangleF(badge.X + 28, badge.Y, 76, 26), Color.White);

            if (connecting)
            {
                DrawSpinner(g, new PointF(img.X + img.Width / 2f, img.Y + img.Height / 2f - 12), 26f, Color.White, spinnerAngle);
                DrawStr(g, "正在连接远程桌面…", UiFont(10.5f, true), new RectangleF(img.X, img.Y + img.Height / 2f + 14, img.Width, 30), Color.White, StringAlignment.Center, StringAlignment.Center, false);
            }
            else
            {
                Font enterFont = UiFont(10.8f, true);
                string enterText = "进入远程桌面";
                float enterW = Math.Max(148f, TextW(g, enterText, enterFont) + 62f);
                RectangleF enterPill = new RectangleF(img.X + (img.Width - enterW) / 2f, img.Y + img.Height / 2f - 24, enterW, 48);
                bool enterHover = IsHover("detail_enter");
                Color eb = enterHover ? AccentHover : Accent;
                FillRound(g, new RectangleF(enterPill.X, enterPill.Y + 5, enterPill.Width, enterPill.Height), 10f, Color.FromArgb(72, 4, 16, 38));
                FillRound(g, enterPill, 10f, eb);
                StrokeRound(g, new RectangleF(enterPill.X + 0.5f, enterPill.Y + 0.5f, enterPill.Width - 1f, enterPill.Height - 1f), 10f, Color.FromArgb(42, 255, 255, 255), 1f);
                float textX = enterPill.X + (enterPill.Width - TextW(g, enterText, enterFont) - 26f) / 2f;
                DrawStr(g, enterText, enterFont, new RectangleF(textX, enterPill.Y, enterPill.Width, enterPill.Height), Color.White, StringAlignment.Near, StringAlignment.Center, false);
                using (Pen ap = new Pen(Color.White, 1.8f))
                {
                    ap.StartCap = LineCap.Round;
                    ap.EndCap = LineCap.Round;
                    float ax = enterPill.Right - 42, ay = enterPill.Y + 24;
                    g.DrawLine(ap, ax, ay, ax + 13, ay);
                    g.DrawLines(ap, new PointF[] { new PointF(ax + 8, ay - 5), new PointF(ax + 13, ay), new PointF(ax + 8, ay + 5) });
                }
            }
            string selId = sel.Id;
            bool hasSavedCode = GetSavedCode(selId).Length == 6;
            AddHit(img, "detail_enter", hasSavedCode ? "使用已保存的验证码直接连接" : "填入该设备 ID 并进入验证码输入", delegate { ConnectFavorite(selId); });

            using (Pen divPen = new Pen(Divider, 1f))
                g.DrawLine(divPen, previewCard.X + 1, img.Bottom, previewCard.Right - 1, img.Bottom);
            StrokeRound(g, new RectangleF(previewCard.X + 0.5f, previewCard.Y + 0.5f, previewCard.Width - 1f, previewCard.Height - 1f), 14f, Border, 1f);
            DrawRecentActionBar(g, previewCard, img.Bottom, sel.Id);

            // Overflow menu
            if (recentMenuOpen)
            {
                RectangleF menu = new RectangleF(menuR.Right - 176, menuR.Bottom + 6, 176, 120);
                FillRound(g, new RectangleF(menu.X + 1, menu.Y + 5, menu.Width, menu.Height), 12f, Color.FromArgb(26, 0, 0, 0));
                FillRound(g, menu, 12f, BgCard);
                StrokeRound(g, new RectangleF(menu.X + 0.5f, menu.Y + 0.5f, menu.Width - 1f, menu.Height - 1f), 12f, Border, 1f);
                RectangleF m1 = new RectangleF(menu.X + 6, menu.Y + 7, menu.Width - 12, 34);
                if (IsHover("detail_menu_copy")) FillRound(g, m1, 8f, Hover);
                Glyph(g, "\uE8C8", IconFont(9.5f), new RectangleF(m1.X + 8, m1.Y, 20, m1.Height), TextSecondary, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, "复制设备 ID", UiFont(8.8f, false), new RectangleF(m1.X + 32, m1.Y, m1.Width - 36, m1.Height), TextPrimary);
                AddHit(m1, "detail_menu_copy", "复制该设备的 ID", delegate
                {
                    CopyToClipboard(selId);
                    recentMenuOpen = false;
                    ShowToast("已复制设备 ID", 1);
                    Invalidate();
                });
                RectangleF m2 = new RectangleF(menu.X + 6, menu.Y + 43, menu.Width - 12, 34);
                if (IsHover("detail_menu_fav")) FillRound(g, m2, 8f, Hover);
                Glyph(g, sel.Favorite ? "\uE735" : "\uE734", IconFont(9.5f), new RectangleF(m2.X + 8, m2.Y, 20, m2.Height), sel.Favorite ? Warning : TextSecondary, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, sel.Favorite ? "移出常用设备" : "添加到常用设备", UiFont(8.8f, false), new RectangleF(m2.X + 32, m2.Y, m2.Width - 36, m2.Height), TextPrimary);
                AddHit(m2, "detail_menu_fav", sel.Favorite ? "移出常用设备" : "添加到常用设备", delegate
                {
                    recentMenuOpen = false;
                    ToggleFavoriteForDevice(selId);
                    Invalidate();
                });
                using (Pen dp = new Pen(Divider, 1f))
                    g.DrawLine(dp, menu.X + 12, menu.Y + 82, menu.Right - 12, menu.Y + 82);
                RectangleF m3 = new RectangleF(menu.X + 6, menu.Y + 86, menu.Width - 12, 30);
                if (IsHover("detail_menu_del")) FillRound(g, m3, 8f, DangerSoft);
                Glyph(g, "\uE74D", IconFont(9.5f), new RectangleF(m3.X + 8, m3.Y, 20, m3.Height), Danger, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, "从列表中移除", UiFont(8.8f, false), new RectangleF(m3.X + 32, m3.Y, m3.Width - 36, m3.Height), Danger);
                AddHit(m3, "detail_menu_del", "从我的设备列表移除该设备", delegate { RemoveDeviceCompletely(selId); });
            }
        }

        private void RenderEmptyHome(Graphics g, int cx, int cw, int h)
        {
            EnsureSelection();
            // Show the device detail layout if any device exists afterwards; otherwise a modern onboarding card.
            List<SidebarDevice> devs = GetSidebarDevices();
            if (devs.Count > 0) { SelectDevice(devs[0].Id); return; }
            int cardW = Math.Min(620, cw);
            int cardH = 360;
            int x = cx + (cw - cardW) / 2;
            int y = 150;
            RectangleF card = new RectangleF(x, y, cardW, cardH);
            DrawCard(g, card, 14f);

            float mid = card.X + card.Width / 2f;
            RectangleF iconC = new RectangleF(mid - 36, card.Y + 44, 72, 72);
            FillRound(g, iconC, 20f, AccentSoft);
            DrawLineIcon(g, "monitor", new RectangleF(mid - 18, card.Y + 62, 36, 36), Accent);
            DrawStr(g, "开始你的第一次远程连接", UiFont(15.5f, true), new RectangleF(card.X + 30, card.Y + 132, card.Width - 60, 34), TextPrimary, StringAlignment.Center, StringAlignment.Center, false);
            DrawStr(g, "输入对方设备 ID 和验证码，或粘贴分享内容自动识别。", UiFont(9.2f, false), new RectangleF(card.X + 30, card.Y + 168, card.Width - 60, 24), TextSecondary, StringAlignment.Center, StringAlignment.Center, false);
            float bw = 168f, bh = 46f, gap = 12f;
            RectangleF primaryR = new RectangleF(mid - bw - gap / 2, card.Y + 214, bw, bh);
            RectangleF secondaryR = new RectangleF(mid + gap / 2, card.Y + 214, bw, bh);
            Button(g, primaryR, "连接远程设备", 0, "empty_connect", true, "前往连接远程设备", delegate { GoPage(1); });
            Button(g, secondaryR, "本机协助", 1, "empty_local", true, "查看本机 ID 和验证码", delegate { GoPage(3); });

            string[] tips = new string[] { "剪贴板一键识别", "白天 / 黑夜双皮肤", "自托管更安全" };
            float chipW = 146f, chipH = 30f, cgap = 10f;
            float totalW = chipW * 3 + cgap * 2;
            float sx = mid - totalW / 2f;
            float cy = card.Y + 290;
            for (int i = 0; i < 3; i++)
            {
                RectangleF chip = new RectangleF(sx + i * (chipW + cgap), cy, chipW, chipH);
                FillRound(g, chip, 15f, BgInput);
                StrokeRound(g, new RectangleF(chip.X + 0.5f, chip.Y + 0.5f, chip.Width - 1f, chip.Height - 1f), 15f, Border, 1f);
                using (SolidBrush dot = new SolidBrush(Success))
                    g.FillEllipse(dot, chip.X + 13, chip.Y + 11.5f, 6, 6);
                DrawStr(g, tips[i], UiFont(8.0f, false), new RectangleF(chip.X + 26, chip.Y, chip.Width - 34, chip.Height), TextSecondary);
            }
        }

        // ---------------- Page 1: connect to peer ----------------
        private void RenderConnect(Graphics g, int cx, int cw, int h)
        {
            DrawPageIntro(g, cx, cw, "连接远程设备", "输入伙伴设备的 ID 和验证码，或从剪贴板快速识别填入");

            Rectangle card, idR, codeR, btnR;
            ConnectLayout(ClientSize.Width, out card, out idR, out codeR, out btnR);
            RectangleF cf = new RectangleF(card.X, card.Y, card.Width, card.Height);
            DrawCard(g, cf, 14f);

            RectangleF ic = new RectangleF(card.X + 30, card.Y + 24, 42, 42);
            FillRound(g, ic, 11f, AccentSoft);
            Glyph(g, "\uE7F4", IconFont(14.5f), ic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "远控伙伴设备", UiFont(11.8f, true), new RectangleF(card.X + 84, card.Y + 20, 300, 26), TextPrimary);
            DrawStr(g, AccountLoggedIn() ? ("已登录 " + settings.AccountUser + "：输入同账户设备 ID 可免验证码直连") : "输入对方分享的 9 位设备 ID 与 6 位连接验证码", UiFont(8.4f, false), new RectangleF(card.X + 84, card.Y + 46, card.Width - 110, 20), AccountLoggedIn() ? Success : TextSecondary, StringAlignment.Near, StringAlignment.Center, true);

            DrawStr(g, "设备 ID", UiFont(8.4f, true), new RectangleF(idR.X + 2, idR.Y - 25, 200, 19), TextSecondary);
            DrawStr(g, "连接验证码", UiFont(8.4f, true), new RectangleF(codeR.X + 2, codeR.Y - 25, 200, 19), TextSecondary);
            DrawInputFrame(g, peerId);
            DrawInputFrame(g, peerCode);

            string idVal = (peerId.Box.Text ?? "").Trim();
            string codeVal = (peerCode.Box.Text ?? "").Trim().ToUpperInvariant();
            bool idOk = Regex.IsMatch(idVal, "^[0-9]{9}$");
            bool codeOk = Regex.IsMatch(codeVal, "^[A-Z0-9]{6}$");
            bool valid = idOk && (codeOk || AccountLoggedIn());
            RectangleF btnF = new RectangleF(btnR.X, btnR.Y, btnR.Width, btnR.Height);
            string connectLabel = connecting ? "正在连接…" : (accountLookupBusy ? "正在查找同账户设备…" : "连接远程设备");
            string connectTip = connecting ? "正在连接远程设备" : (accountLookupBusy ? "正在获取同账户免密凭据" : (codeOk ? "连接远程设备" : "同账户免密连接：只需填写设备 ID"));
            Button(g, btnF, connectLabel, 0, "connect_btn", valid && !connecting && !accountLookupBusy, connectTip, delegate { StartConnect(); });

            RectangleF strip = new RectangleF(card.X + 30, card.Y + 340, card.Width - 60, 40);
            bool stripHover = IsHover("clipboard_strip");
            FillRound(g, strip, 9f, stripHover ? (dark ? Color.FromArgb(30, 52, 86) : Color.FromArgb(228, 240, 255)) : AccentSoft);
            StrokeRound(g, new RectangleF(strip.X + 0.5f, strip.Y + 0.5f, strip.Width - 1f, strip.Height - 1f), 9f, stripHover ? Accent : AccentBorder, 1f);
            RectangleF cb = new RectangleF(strip.X + 12, strip.Y + 12, 16, 16);
            FillRound(g, cb, 4.5f, Accent);
            Glyph(g, "\uE73E", IconFont(7.2f), cb, Color.White, StringAlignment.Center, StringAlignment.Center);
            Color stripText = dark ? Color.FromArgb(178, 204, 248) : Color.FromArgb(58, 111, 201);
            string clipLabel = "从剪贴板识别设备 ID 和验证码";
            string link = "读取剪贴板";
            Font lf = UiFont(8.5f, true);
            float lw = TextW(g, link, lf);
            float txtMax = strip.Width - 64 - lw - 22;
            DrawStr(g, clipLabel, UiFont(8.2f, false), new RectangleF(cb.Right + 8, strip.Y, txtMax, strip.Height), stripText, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, link, lf, new RectangleF(strip.Right - 12 - lw, strip.Y, lw + 2, strip.Height), Accent, StringAlignment.Near, StringAlignment.Center, false);
            AddHit(strip, "clipboard_strip", "点击读取剪贴板中的设备 ID 和验证码", delegate { ReadClipboardId(); });

            // Right compact local-assist card
            int rcX = card.Right + 20;
            int rcW = cx + cw - rcX;
            if (rcW >= 250)
            {
                RectangleF rc = new RectangleF(rcX, card.Y, rcW, card.Height);
                DrawCard(g, rc, 14f);
                RectangleF mini = new RectangleF(rc.X + 14, rc.Y + 14, rc.Width - 28, 84);
                bool onlineMini = allowAssist && engineState == "online";
                Color ma = onlineMini ? Color.FromArgb(36, 114, 246) : (allowAssist ? Color.FromArgb(62, 120, 228) : Color.FromArgb(125, 139, 162));
                Color mb = onlineMini ? Color.FromArgb(63, 157, 255) : (allowAssist ? Color.FromArgb(100, 158, 248) : Color.FromArgb(158, 171, 192));
                using (GraphicsPath mp = RoundRectPath(mini, 11f))
                {
                    using (LinearGradientBrush lb = new LinearGradientBrush(mini, ma, mb, 18f)) g.FillPath(lb, mp);
                    GraphicsState hs = g.Save();
                    g.SetClip(mp);
                    using (Pen ep = new Pen(Color.FromArgb(24, 255, 255, 255), 1.1f))
                    {
                        g.DrawEllipse(ep, mini.Right - 58, mini.Y - 38, 100, 100);
                        g.DrawEllipse(ep, mini.Right - 36, mini.Y - 16, 60, 60);
                    }
                    g.Restore(hs);
                }
                DrawStr(g, onlineMini ? "本机可被协助" : (allowAssist ? "本机正在上线" : "远程协助已暂停"), UiFont(10.4f, true),
                    new RectangleF(mini.X + 14, mini.Y + 12, mini.Width - 44, 24), Color.White);
                string miniSub = onlineMini ? "等待对方连接本机" : (allowAssist ? "正在连接协助服务器…" : "未开启本机协助");
                DrawStr(g, miniSub, UiFont(7.5f, false), new RectangleF(mini.X + 14, mini.Y + 39, mini.Width - 28, 30), Color.FromArgb(228, 242, 252, 255), StringAlignment.Near, StringAlignment.Near, true);
                AddHit(mini, "connect_mini_hero", "查看本机协助完整信息", delegate { GoPage(3); });

                float ix = rc.X + 20;
                float iw = rc.Width - 40;
                DrawStr(g, "本机设备 ID", UiFont(8.0f, false), new RectangleF(ix, rc.Y + 112, iw, 18), TextSecondary);
                string idDisp = localId.Length == 9 ? FormatId(localId) : "正在获取…";
                DrawStr(g, idDisp, localId.Length == 9 ? NumFont(16f, true) : UiFont(10.5f, false),
                    new RectangleF(ix, rc.Y + 130, iw - 36, 32), localId.Length == 9 ? TextPrimary : TextMuted, StringAlignment.Near, StringAlignment.Center, false);
                if (localId.Length == 9)
                    IconButton(g, new RectangleF(rc.Right - 20 - 32, rc.Y + 131, 32, 32), "\uE8C8", 9.8f, "connect_copy_id", "复制本机设备 ID", delegate { CopyLocalId(); });

                DrawStr(g, "本机验证码", UiFont(8.0f, false), new RectangleF(ix, rc.Y + 170, iw, 18), TextSecondary);
                string pwdDisp = !allowAssist ? "------" : (localPwd.Length == 0 ? "------" : (settings.ShowPassword ? localPwd : "••••••"));
                DrawStr(g, pwdDisp, (pwdDisp == "------") ? NumFont(14f, true) : NumFont(16f, true),
                    new RectangleF(ix, rc.Y + 188, iw - 36, 32), pwdDisp == "------" ? TextMuted : Accent, StringAlignment.Near, StringAlignment.Center, false);
                if (allowAssist)
                    EyeButton(g, new RectangleF(rc.Right - 20 - 32, rc.Y + 189, 32, 32), settings.ShowPassword, "connect_eye", settings.ShowPassword ? "隐藏验证码" : "显示验证码", delegate { ToggleShowPassword(); });

                RectangleF shareR = new RectangleF(ix, rc.Y + 242, iw, 42);
                Button(g, shareR, "复制并分享", 1, "connect_share", allowAssist && localId.Length == 9 && localPwd.Length > 0,
                    "复制本机设备 ID 和验证码", delegate { CopyShareInfo(); });

                RectangleF toggleRow = new RectangleF(ix - 4, rc.Y + 304, iw + 8, 40);
                if (IsHover("connect_assist_toggle")) FillRound(g, toggleRow, 8f, Hover);
                DrawStr(g, "允许他人远程协助", UiFont(8.8f, false), new RectangleF(toggleRow.X + 8, toggleRow.Y, toggleRow.Width - 62, toggleRow.Height), allowAssist ? TextPrimary : TextSecondary);
                RectangleF sw = new RectangleF(toggleRow.Right - 54, toggleRow.Y + 9, 44, 22);
                DrawSwitch(g, sw, allowAssist);
                AddHit(toggleRow, "connect_assist_toggle", allowAssist ? "点击暂停本机被协助" : "点击开启远程协助", delegate { ToggleAllowAssist(); });
            }

            // Recent chips below the connect card
            float ry = card.Bottom + 20;
            DrawStr(g, "最近连接", UiFont(10.0f, true), new RectangleF(cx, ry, 120, 24), TextPrimary);
            if (settings.Recent.Count > 0)
            {
                RectangleF clrR = new RectangleF(cx + cw - 54, ry, 54, 24);
                bool clrH = IsHover("recent_clear");
                DrawStr(g, "清空", UiFont(8.4f, false), clrR, clrH ? Accent : TextMuted, StringAlignment.Far, StringAlignment.Center, false);
                AddHit(clrR, "recent_clear", "清空最近连接记录", delegate { ClearRecent(); });
            }
            float chipsY = ry + 32;
            if (settings.Recent.Count == 0)
            {
                DrawStr(g, "暂无最近连接 · 连接过的设备会自动出现在左侧“我的设备”", UiFont(8.5f, false), new RectangleF(cx + 2, chipsY, cw - 10, 34), TextMuted, StringAlignment.Near, StringAlignment.Center, false);
            }
            else
            {
                float chipX = cx;
                float maxY = h - 48;
                for (int i = 0; i < settings.Recent.Count && i < 10; i++)
                {
                    RecentEntry re = settings.Recent[i];
                    string id = re.Id;
                    string disp = FormatId(id);
                    Font cf2 = NumFont(8.8f, false);
                    float tw = TextW(g, disp, cf2);
                    float chipW = tw + 54f;
                    if (chipX + chipW > cx + cw - 4)
                    {
                        chipX = cx;
                        chipsY += 42f;
                    }
                    if (chipsY + 36 > maxY) break;
                    RectangleF chip = new RectangleF(chipX, chipsY, chipW, 36);
                    string ck = "recent_chip_" + i;
                    bool ch = IsHover(ck);
                    FillRound(g, chip, 10f, ch ? AccentSoft : BgCard);
                    StrokeRound(g, new RectangleF(chip.X + 0.5f, chip.Y + 0.5f, chip.Width - 1f, chip.Height - 1f), 10f, ch ? Accent : Border, 1f);
                    RectangleF dic = new RectangleF(chip.X + 9, chip.Y + 8, 20, 20);
                    FillRound(g, dic, 6f, ch ? Accent : Color.FromArgb(dark ? 44 : 60, 135, 250));
                    Glyph(g, "\uE7F4", IconFont(7.5f), dic, Color.White, StringAlignment.Center, StringAlignment.Center);
                    DrawStr(g, disp, cf2, new RectangleF(chip.X + 35, chip.Y, chipW - 41, chip.Height), ch ? Accent : TextSecondary, StringAlignment.Near, StringAlignment.Center, false);
                    string idCopy = id;
                    AddHit(chip, ck, "填入设备 ID " + disp + " 并继续", delegate { UseRecent(idCopy); });
                    chipX += chipW + 10f;
                }
            }
        }

        // ---------------- Page 2: all devices ----------------
        private void AllDevicesGridMetrics(int listCardW, int listCardH, out int cols, out float cardW, out float cardH, out float gap, out int visibleRows)
        {
            gap = 14f;
            cols = 3;
            float innerW = listCardW - 40f;
            cardW = (innerW - gap * (cols - 1)) / cols;
            if (cardW < 190f)
            {
                cols = 2;
                cardW = (innerW - gap) / 2f;
            }
            cardH = 160f;
            float contentH = listCardH - 54f - 18f;
            visibleRows = Math.Max(1, (int)Math.Floor((contentH + gap) / (cardH + gap)));
        }

        private void RenderAllDevices(Graphics g, int cx, int cw, int h)
        {
            DrawPageIntro(g, cx, cw, "全部设备", "同账户设备自动同步，收藏常用设备一键直达");
            RectangleF newBtn = new RectangleF(cx + cw - 118, 72, 118, 38);
            Button(g, newBtn, "连接新设备", 0, "all_new_connect", true, "前往连接远程设备", delegate { GoPage(1); });

            Rectangle addCard, listCard, fidR, fnoteR, favBtnR;
            AllDevicesLayout(ClientSize.Width, ClientSize.Height, out addCard, out listCard, out fidR, out fnoteR, out favBtnR);
            RectangleF addF = new RectangleF(addCard.X, addCard.Y, addCard.Width, addCard.Height);
            DrawCard(g, addF, 14f);
            DrawStr(g, "添加常用设备", UiFont(10.8f, true), new RectangleF(addCard.X + 30, addCard.Y + 16, 300, 26), TextPrimary);
            DrawStr(g, "输入 9 位设备 ID 和备注，收藏后会出现在下方快捷启动卡片中", UiFont(8.3f, false),
                new RectangleF(addCard.X + 30, addCard.Y + 42, addCard.Width - 60, 20), TextSecondary);
            DrawInputFrame(g, favId);
            DrawInputFrame(g, favNote);
            RectangleF addBtnF = new RectangleF(favBtnR.X, favBtnR.Y, favBtnR.Width, favBtnR.Height);
            Button(g, addBtnF, "添加收藏", 0, "add_fav", true, "添加到常用设备", delegate { AddFavorite(); });

            RectangleF listF = new RectangleF(listCard.X, listCard.Y, listCard.Width, listCard.Height);
            DrawCard(g, listF, 14f);
            List<SidebarDevice> devs = GetSidebarDevices();
            DrawStr(g, "快捷启动", UiFont(10.4f, true), new RectangleF(listCard.X + 24, listCard.Y + 12, 160, 26), TextPrimary);
            DrawStr(g, devs.Count + " 台设备 · " + settings.Favorites.Count + " 台常用", UiFont(8.2f, false),
                new RectangleF(listCard.X + listCard.Width - 240, listCard.Y + 12, 216, 26), TextMuted, StringAlignment.Far, StringAlignment.Center, false);
            using (Pen dp = new Pen(Divider, 1f))
                g.DrawLine(dp, listCard.X + 20, listCard.Y + 45, listCard.Right - 20, listCard.Y + 45);

            int startY = listCard.Y + 52;
            int cols;
            float cardW, cardH, gap;
            int visibleRows;
            AllDevicesGridMetrics(listCard.Width, listCard.Height, out cols, out cardW, out cardH, out gap, out visibleRows);
            if (devs.Count == 0)
            {
                float midX = listCard.X + listCard.Width / 2f;
                RectangleF eic = new RectangleF(midX - 28, listCard.Y + 82, 56, 56);
                FillRound(g, eic, 14f, AccentSoft);
                Glyph(g, "\uE7F4", IconFont(19f), eic, Accent, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, "暂无设备", UiFont(11f, true), new RectangleF(listCard.X + 20, listCard.Y + 150, listCard.Width - 40, 26), TextPrimary, StringAlignment.Center, StringAlignment.Center, false);
                DrawStr(g, "在上方输入设备 ID 添加常用设备，或点击右上角“连接新设备”", UiFont(8.6f, false),
                    new RectangleF(listCard.X + 20, listCard.Y + 178, listCard.Width - 40, 22), TextSecondary, StringAlignment.Center, StringAlignment.Center, false);
                return;
            }

            int totalRows = (devs.Count + cols - 1) / cols;
            int maxScroll = Math.Max(0, totalRows - visibleRows);
            if (allDevicesScroll < 0) allDevicesScroll = 0;
            if (allDevicesScroll > maxScroll) allDevicesScroll = maxScroll;
            int endRow = Math.Min(totalRows, allDevicesScroll + visibleRows);
            for (int rowIdx = allDevicesScroll; rowIdx < endRow; rowIdx++)
            {
                for (int col = 0; col < cols; col++)
                {
                    int idx = rowIdx * cols + col;
                    if (idx >= devs.Count) break;
                    SidebarDevice d = devs[idx];
                    float x = listCard.X + 20 + col * (cardW + gap);
                    float y = startY + (rowIdx - allDevicesScroll) * (cardH + gap);
                    RectangleF card = new RectangleF(x, y, cardW, cardH);
                    string cardKey = "all_card_" + d.Id;
                    bool hov = IsHover(cardKey);
                    using (GraphicsPath cp = RoundRectPath(card, 14f))
                    {
                        using (SolidBrush baseFill = new SolidBrush(dark ? Color.FromArgb(21, 33, 52) : Color.FromArgb(226, 236, 250)))
                            g.FillPath(baseFill, cp);
                        GraphicsState cs = g.Save();
                        g.SetClip(cp);
                        Image thumb = GetRemotePreviewImage(d.Id);
                        if (thumb != null)
                        {
                            InterpolationMode oldInterp = g.InterpolationMode;
                            PixelOffsetMode oldPixel = g.PixelOffsetMode;
                            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                            DrawCoverImage(g, thumb, card);
                            g.InterpolationMode = oldInterp;
                            g.PixelOffsetMode = oldPixel;
                        }
                        else
                        {
                            using (LinearGradientBrush fb = new LinearGradientBrush(
                                new RectangleF(card.X, card.Y, card.Width, card.Height),
                                Color.FromArgb(32, 86, 166), Color.FromArgb(18, 43, 92), 35f))
                                g.FillRectangle(fb, card);
                            using (SolidBrush glow = new SolidBrush(Color.FromArgb(26, 255, 255, 255)))
                                g.FillEllipse(glow, card.Right - 120, card.Y - 50, 180, 180);
                            Glyph(g, "\uE7F4", IconFont(32f), new RectangleF(card.X, card.Y + 24, card.Width, card.Height - 44),
                                Color.FromArgb(46, 255, 255, 255), StringAlignment.Center, StringAlignment.Center);
                        }
                        using (LinearGradientBrush ov = new LinearGradientBrush(
                            new RectangleF(card.X, card.Y, card.Width, card.Height),
                            Color.FromArgb(62, 4, 12, 28), Color.FromArgb(196, 4, 12, 28), 90f))
                            g.FillRectangle(ov, card);
                        using (LinearGradientBrush topBand = new LinearGradientBrush(
                            new RectangleF(card.X, card.Y, card.Width, 68f),
                            Color.FromArgb(128, 3, 9, 22), Color.FromArgb(0, 3, 9, 22), 90f))
                            g.FillRectangle(topBand, card.X, card.Y, card.Width, 68f);
                        if (hov)
                            using (SolidBrush hv = new SolidBrush(Color.FromArgb(30, 90, 160, 255)))
                                g.FillRectangle(hv, card);
                        g.Restore(cs);
                    }
                    StrokeRound(g, new RectangleF(card.X + 0.5f, card.Y + 0.5f, card.Width - 1f, card.Height - 1f), 14f,
                        hov ? Accent : Color.FromArgb(dark ? 54 : 70, 150, 185, 235), hov ? 1.6f : 1f);

                    DrawStr(g, d.Name, UiFont(10.2f, true), new RectangleF(card.X + 16, card.Y + 13, card.Width - 64, 24),
                        Color.White, StringAlignment.Near, StringAlignment.Center, true);
                    using (SolidBrush dot = new SolidBrush(d.Online ? Color.FromArgb(235, 66, 225, 165) : Color.FromArgb(200, 170, 185, 205)))
                        g.FillEllipse(dot, card.X + 16, card.Y + 45, 6, 6);
                    string status;
                    if (!d.Online) status = (d.Favorite ? "常用设备" : (d.AccountSynced ? "同账户设备" : "最近连接")) + " · 离线";
                    else if (d.AccountSynced && !d.Favorite) status = "同账户设备 · 在线";
                    else status = (d.Favorite ? "常用设备" : "最近连接") + " · 在线";
                    DrawStr(g, status, UiFont(7.8f, false), new RectangleF(card.X + 27, card.Y + 39, card.Width - 76, 18),
                        Color.FromArgb(224, 232, 245, 255), StringAlignment.Near, StringAlignment.Center, false);

                    string id = d.Id;
                    DrawStr(g, FormatId(id), NumFont(8.8f, false), new RectangleF(card.X + 16, card.Bottom - 38, card.Width - 76, 24),
                        Color.FromArgb(224, 232, 242, 255), StringAlignment.Near, StringAlignment.Center, false);

                    if (!d.AccountSynced)
                    {
                        RectangleF delC = new RectangleF(card.Right - 36, card.Y + 9, 27, 27);
                        string delKey = "all_card_del_" + id;
                        bool delHov = IsHover(delKey);
                        FillRound(g, delC, 13.5f, delHov ? Color.FromArgb(220, 190, 48, 56) : Color.FromArgb(110, 8, 18, 34));
                        Glyph(g, "\uE74D", IconFont(8.6f), delC, Color.White, StringAlignment.Center, StringAlignment.Center);
                        AddHit(delC, delKey, "从设备列表移除", delegate { RemoveDeviceCompletely(id); });
                    }

                    string goKey = "all_card_go_" + id;
                    bool goHov = IsHover(goKey);
                    RectangleF goC = new RectangleF(card.Right - 42, card.Bottom - 40, 28, 28);
                    FillRound(g, goC, 14f, (goHov || hov) ? Accent : Color.FromArgb(150, 255, 255, 255));
                    DrawLineIcon(g, "arrow", new RectangleF(goC.X + 4, goC.Y + 4, 20, 20), (goHov || hov) ? Color.White : Color.FromArgb(24, 44, 78));

                    AddHit(card, cardKey, "查看设备 " + FormatId(id), delegate { SelectDevice(id); });
                    RectangleF goHit = new RectangleF(goC.X - 4, goC.Y - 4, goC.Width + 8, goC.Height + 8);
                    AddHit(goHit, goKey, GetSavedCode(id).Length == 6 ? "直接连接 " + FormatId(id) : "连接设备 " + FormatId(id), delegate { ConnectFavorite(id); });
                }
            }

            if (maxScroll > 0)
            {
                float trackX = listCard.Right - 9;
                float trackTop = startY + 4;
                float trackH = Math.Min(listCard.Bottom - 12 - trackTop, visibleRows * (cardH + gap) - gap);
                FillRound(g, new RectangleF(trackX, trackTop, 3, trackH), 1.5f, Divider);
                float thumbH = Math.Max(26f, trackH * visibleRows / (float)totalRows);
                float thumbY = trackTop + (trackH - thumbH) * allDevicesScroll / (float)maxScroll;
                FillRound(g, new RectangleF(trackX, thumbY, 3, thumbH), 1.5f, dark ? Color.FromArgb(74, 96, 134) : Color.FromArgb(184, 198, 220));
            }
        }

        // ---------------- Page 3: local assist ----------------
        private void RenderLocalAssist(Graphics g, int cx, int cw, int h)
        {
            DrawPageIntro(g, cx, cw, "本机协助", "把本机设备 ID 和验证码告诉协助方，对方即可远程控制这台电脑");

            RectangleF hero = new RectangleF(cx, 134, cw, 116);
            bool online = allowAssist && engineState == "online";
            Color ha, hb;
            if (online) { ha = Color.FromArgb(34, 110, 244); hb = Color.FromArgb(66, 158, 255); }
            else if (allowAssist) { ha = Color.FromArgb(60, 118, 226); hb = Color.FromArgb(98, 156, 246); }
            else { ha = dark ? Color.FromArgb(46, 58, 80) : Color.FromArgb(128, 142, 165); hb = dark ? Color.FromArgb(62, 77, 103) : Color.FromArgb(160, 173, 194); }
            using (GraphicsPath hp = RoundRectPath(hero, 14f))
            {
                using (LinearGradientBrush lb = new LinearGradientBrush(hero, ha, hb, 18f))
                    g.FillPath(lb, hp);
                GraphicsState hs = g.Save();
                g.SetClip(hp);
                using (Pen ep = new Pen(Color.FromArgb(24, 255, 255, 255), 1.2f))
                {
                    g.DrawEllipse(ep, hero.Right - 176, hero.Y - 112, 280, 280);
                    g.DrawEllipse(ep, hero.Right - 130, hero.Y - 66, 188, 188);
                }
                using (SolidBrush glow = new SolidBrush(Color.FromArgb(20, 255, 255, 255)))
                    g.FillEllipse(glow, hero.Right - 92, hero.Y + 14, 124, 124);
                g.Restore(hs);
            }
            string stateTitle = online ? "本机可被协助" : (allowAssist ? "本机正在上线" : "远程协助已暂停");
            string stateSub = online ? "当前允许他人通过下方设备 ID 和验证码远程协助本机"
                : (allowAssist ? (engineDetail.Length > 0 ? engineDetail : "正在连接协助服务器…") : "打开“允许他人远程协助”开关后即可重新上线");
            DrawStr(g, stateTitle, UiFont(15.8f, true), new RectangleF(hero.X + 28, hero.Y + 16, hero.Width - 150, 34), Color.White);
            DrawStr(g, stateSub, UiFont(8.8f, false), new RectangleF(hero.X + 28, hero.Y + 52, hero.Width - 170, 38),
                Color.FromArgb(228, 242, 252, 255), StringAlignment.Near, StringAlignment.Near, true);
            RectangleF shieldC = new RectangleF(hero.Right - 108, hero.Y + 22, 70, 70);
            FillRound(g, shieldC, 35f, Color.FromArgb(34, 255, 255, 255));
            Glyph(g, "\uE72E", IconFont(25f), shieldC, Color.White, StringAlignment.Center, StringAlignment.Center);
            if (allowAssist && engineState != "online")
                DrawSpinner(g, new PointF(hero.Right - 36, hero.Y + 34), 18f, Color.FromArgb(235, 255, 255, 255), spinnerAngle);

            RectangleF card = new RectangleF(cx, 268, cw, 232);
            DrawCard(g, card, 14f);
            DrawStr(g, "本设备信息", UiFont(10.8f, true), new RectangleF(card.X + 28, card.Y + 14, 220, 26), TextPrimary);
            RectangleF toggleR = new RectangleF(card.Right - 28 - 44, card.Y + 18, 44, 22);
            Font tlFont = UiFont(8.8f, false);
            string tl = "允许他人远程协助";
            float tlW = TextW(g, tl, tlFont);
            DrawStr(g, tl, tlFont, new RectangleF(toggleR.X - 12 - tlW, toggleR.Y, tlW + 2, toggleR.Height), allowAssist ? TextPrimary : TextSecondary, StringAlignment.Far, StringAlignment.Center, false);
            DrawSwitch(g, toggleR, allowAssist);
            AddHit(new RectangleF(toggleR.X - 12 - tlW, toggleR.Y - 7, tlW + 12 + 44, toggleR.Height + 14), "assist_toggle",
                allowAssist ? "点击暂停本机被协助" : "点击开启远程协助", delegate { ToggleAllowAssist(); });
            using (Pen dp = new Pen(Divider, 1f))
                g.DrawLine(dp, card.X + 28, card.Y + 54, card.Right - 28, card.Y + 54);

            if (!allowAssist)
            {
                float centerX = card.X + card.Width / 2f;
                RectangleF circle = new RectangleF(centerX - 26, card.Y + 82, 52, 52);
                FillRound(g, circle, 26f, AccentSoft);
                Glyph(g, "\uE72E", IconFont(19f), circle, Accent, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, "远程协助已暂停", UiFont(11.5f, true), new RectangleF(centerX - 200, card.Y + 140, 400, 26), TextPrimary, StringAlignment.Center, StringAlignment.Center, false);
                DrawStr(g, "打开右上角的“允许他人远程协助”开关即可重新接受协助", UiFont(8.7f, false), new RectangleF(centerX - 260, card.Y + 168, 520, 22), TextSecondary, StringAlignment.Center, StringAlignment.Center, false);
            }
            else if (engineState == "online") DrawAssistOnlineBodyNew(g, card);
            else DrawAssistStartingBodyNew(g, card);

            int gap = 16;
            float tw = (cw - gap * 2) / 3f;
            float ty = card.Bottom + 20;
            RectangleF t1 = new RectangleF(cx, ty, tw, 96);
            RectangleF t2 = new RectangleF(cx + tw + gap, ty, tw, 96);
            RectangleF t3 = new RectangleF(cx + (tw + gap) * 2, ty, tw, 96);
            string sigVal; Color sigCol;
            if (engineState == "online") { sigVal = "已连接"; sigCol = Success; }
            else if (engineState == "starting") { sigVal = "连接中…"; sigCol = Warning; }
            else if (engineState == "paused") { sigVal = "未启动"; sigCol = TextMuted; }
            else { sigVal = "重连中…"; sigCol = Danger; }
            DrawInfoTile(g, t1, "\uE774", "信令服务器", sigVal, sigCol, host.ServerAddress);
            DrawInfoTile(g, t2, "\uE83D", "协助状态", allowAssist ? "允许协助" : "已暂停", allowAssist ? Success : TextMuted, "ID 连接模式");
            DrawInfoTile(g, t3, "\uE946", "客户端版本", "v" + EngineHost.ClientVersion, TextPrimary, "自托管客户端 · 一键更新");
        }

        private void DrawAssistOnlineBodyNew(Graphics g, RectangleF card)
        {
            float col1 = card.X + 30;
            float col2 = card.X + Math.Max(310f, (float)Math.Round(card.Width * 0.42f));

            DrawStr(g, "本设备 ID", UiFont(8.4f, true), new RectangleF(col1, card.Y + 68, 180, 20), TextSecondary);
            string idDisp = localId.Length == 9 ? FormatId(localId) : "正在获取…";
            Font idFont = localId.Length == 9 ? NumFont(23f, true) : UiFont(13f, false);
            DrawStr(g, idDisp, idFont, new RectangleF(col1, card.Y + 88, 224, 46), localId.Length == 9 ? TextPrimary : TextMuted, StringAlignment.Near, StringAlignment.Center, false);
            if (localId.Length == 9)
                IconButton(g, new RectangleF(col1 + 232, card.Y + 95, 32, 32), "\uE8C8", 10f, "copy_id", "复制本机设备 ID", delegate { CopyLocalId(); });

            DrawStr(g, "本设备验证码", UiFont(8.4f, true), new RectangleF(col2, card.Y + 68, 180, 20), TextSecondary);
            string pwdDisp;
            if (refreshingPwd) pwdDisp = "更新中…";
            else if (localPwd.Length == 0) pwdDisp = "------";
            else pwdDisp = settings.ShowPassword ? localPwd : "••••••";
            Font pwdFont = (refreshingPwd || localPwd.Length == 0) ? UiFont(13f, false) : NumFont(23f, true);
            Color pwdColor = (refreshingPwd || localPwd.Length == 0) ? TextMuted : Accent;
            DrawStr(g, pwdDisp, pwdFont, new RectangleF(col2, card.Y + 88, 154, 46), pwdColor, StringAlignment.Near, StringAlignment.Center, false);
            float iconX = col2 + 152;
            EyeButton(g, new RectangleF(iconX, card.Y + 96, 30, 32), settings.ShowPassword, "eye_pwd",
                settings.ShowPassword ? "隐藏验证码" : "显示验证码", delegate { ToggleShowPassword(); });
            IconButton(g, new RectangleF(iconX + 31, card.Y + 96, 30, 32), "\uE72C", 10f, "refresh_pwd", "刷新验证码", delegate { RefreshPassword(); });
            IconButton(g, new RectangleF(iconX + 62, card.Y + 96, 30, 32), "\uE70F", 10f, "edit_pwd", "修改验证码", delegate { OpenEditPasswordDialog(); });

            RectangleF shareR = new RectangleF(card.Right - 30 - 136, card.Y + 94, 136, 42);
            Button(g, shareR, "复制并分享", 1, "share_btn", localId.Length == 9 && localPwd.Length > 0, "复制设备 ID 和验证码分享给协助方", delegate { CopyShareInfo(); });
            DrawStr(g, "含 ID 和验证码", UiFont(7.6f, false), new RectangleF(shareR.X, shareR.Bottom + 2, shareR.Width, 18), TextMuted, StringAlignment.Center, StringAlignment.Center, false);

            Glyph(g, "\uE83D", IconFont(9.5f), new RectangleF(card.X + 30, card.Bottom - 38, 20, 20), TextMuted, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "仅分享给信任的人 · 连接后对方可操控本机桌面", UiFont(8.1f, false), new RectangleF(card.X + 52, card.Bottom - 38, card.Width - 100, 20), TextMuted);
        }

        private void DrawAssistStartingBodyNew(Graphics g, RectangleF card)
        {
            float col1 = card.X + 30;
            float col2 = card.X + Math.Max(310f, (float)Math.Round(card.Width * 0.42f));
            DrawStr(g, "本设备 ID", UiFont(8.4f, true), new RectangleF(col1, card.Y + 68, 180, 20), TextSecondary);
            DrawStr(g, "正在获取…", UiFont(13f, false), new RectangleF(col1, card.Y + 88, 224, 46), TextMuted);
            DrawStr(g, "本设备验证码", UiFont(8.4f, true), new RectangleF(col2, card.Y + 68, 180, 20), TextSecondary);
            DrawStr(g, "------", NumFont(21f, true), new RectangleF(col2, card.Y + 88, 154, 46), TextMuted);
            RectangleF sr = new RectangleF(card.Right - 30 - 136, card.Y + 94, 136, 42);
            Button(g, sr, "复制并分享", 1, "share_btn", false, "", null);
            DrawStr(g, "含 ID 和验证码", UiFont(7.6f, false), new RectangleF(sr.X, sr.Bottom + 2, sr.Width, 18), TextMuted, StringAlignment.Center, StringAlignment.Center, false);
            DrawSpinner(g, new PointF(card.X + 40, card.Bottom - 28), 14f, Accent, spinnerAngle);
            DrawStr(g, engineDetail, UiFont(8.5f, false), new RectangleF(card.X + 54, card.Bottom - 40, card.Width - 100, 24), TextSecondary);
        }

        private void DrawInfoTile(Graphics g, RectangleF r, string glyph, string label, string value, Color valueColor, string sub)
        {
            DrawCard(g, r, 12f);
            RectangleF ic = new RectangleF(r.X + 18, r.Y + 26, 38, 38);
            FillRound(g, ic, 10f, AccentSoft);
            Glyph(g, glyph, IconFont(13.5f), ic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, label, UiFont(8.0f, false), new RectangleF(r.X + 66, r.Y + 14, r.Width - 80, 20), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, value, UiFont(10.8f, true), new RectangleF(r.X + 66, r.Y + 34, r.Width - 80, 24), valueColor, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, sub, UiFont(7.9f, false), new RectangleF(r.X + 18, r.Y + 68, r.Width - 36, 18), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
        }

        // ---------------- Modern desktop preview & action bar ----------------
        private void DrawMountainPreview(Graphics g, RectangleF card, RectangleF r, string deviceId)
        {
            GraphicsState state = g.Save();
            Image remoteThumb = GetRemotePreviewImage(deviceId);
            if (remoteThumb != null)
            {
                using (GraphicsPath clip = RoundRectPath(card, 14f))
                {
                    g.SetClip(clip);
                    InterpolationMode oldInterp = g.InterpolationMode;
                    PixelOffsetMode oldPixel = g.PixelOffsetMode;
                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                    g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                    DrawCoverImage(g, remoteThumb, r);
                    g.InterpolationMode = oldInterp;
                    g.PixelOffsetMode = oldPixel;

                    float x = r.X, y = r.Y, w = r.Width, h = r.Height;
                    // Keep the badge and the central "enter remote desktop" button readable
                    // while still showing the remote computer's real desktop wallpaper.
                    using (LinearGradientBrush topShade = new LinearGradientBrush(
                        new RectangleF(x, y, w, h * 0.34f),
                        Color.FromArgb(86, 4, 12, 28), Color.FromArgb(0, 4, 12, 28), 90f))
                        g.FillRectangle(topShade, x, y, w, h * 0.34f);
                    using (LinearGradientBrush bottomShade = new LinearGradientBrush(
                        new RectangleF(x, y + h * 0.36f, w, h * 0.64f),
                        Color.FromArgb(0, 4, 12, 28), Color.FromArgb(138, 4, 12, 28), 90f))
                        g.FillRectangle(bottomShade, x, y + h * 0.36f, w, h * 0.64f);
                    using (SolidBrush vignette = new SolidBrush(Color.FromArgb(dark ? 40 : 18, 4, 12, 28)))
                        g.FillRectangle(vignette, x, y, w, h);
                }
                g.Restore(state);
                return;
            }
            using (GraphicsPath clip = RoundRectPath(card, 14f))
            {
                g.SetClip(clip);
                float x = r.X, y = r.Y, w = r.Width, h = r.Height;
                // Cool blue enterprise wallpaper, calmer than the old warm landscape.
                using (LinearGradientBrush sky = new LinearGradientBrush(new RectangleF(x, y, w, h),
                    Color.FromArgb(21, 44, 99), Color.FromArgb(62, 130, 214), 90f))
                    g.FillRectangle(sky, x, y, w, h);
                using (LinearGradientBrush sky2 = new LinearGradientBrush(new RectangleF(x, y + h * 0.25f, w, h * 0.5f),
                    Color.FromArgb(0, 92, 172, 255), Color.FromArgb(145, 150, 214, 255), 90f))
                    g.FillRectangle(sky2, x, y + h * 0.25f, w, h * 0.5f);

                // soft light bloom
                using (SolidBrush sun = new SolidBrush(Color.FromArgb(44, 235, 247, 255)))
                    g.FillEllipse(sun, x + w * 0.69f, y + h * 0.03f, w * 0.22f, h * 0.30f);
                using (SolidBrush sun2 = new SolidBrush(Color.FromArgb(34, 255, 255, 255)))
                    g.FillEllipse(sun2, x + w * 0.76f, y + h * 0.10f, w * 0.09f, h * 0.12f);

                // fine grid horizon accent
                using (Pen gp = new Pen(Color.FromArgb(22, 255, 255, 255), 1f))
                {
                    for (int i = 1; i < 6; i++)
                        g.DrawLine(gp, x + w * 0.5f, y + h * 0.56f, x + w * (0.06f * i), y + h);
                    for (int i = 1; i < 4; i++)
                        g.DrawLine(gp, x, y + h * (0.60f + i * 0.075f), x + w, y + h * (0.60f + i * 0.075f));
                }

                PointF[] back = new PointF[]
                {
                    new PointF(x, y + h * 0.64f), new PointF(x + w * 0.08f, y + h * 0.49f),
                    new PointF(x + w * 0.17f, y + h * 0.55f), new PointF(x + w * 0.28f, y + h * 0.37f),
                    new PointF(x + w * 0.38f, y + h * 0.52f), new PointF(x + w * 0.48f, y + h * 0.33f),
                    new PointF(x + w * 0.59f, y + h * 0.50f), new PointF(x + w * 0.71f, y + h * 0.39f),
                    new PointF(x + w * 0.82f, y + h * 0.52f), new PointF(x + w * 0.92f, y + h * 0.41f),
                    new PointF(x + w, y + h * 0.50f), new PointF(x + w, y + h), new PointF(x, y + h)
                };
                using (LinearGradientBrush bm = new LinearGradientBrush(new RectangleF(x, y, w, h),
                    Color.FromArgb(170, 77, 116, 178), Color.FromArgb(150, 36, 62, 112), 90f))
                    g.FillPolygon(bm, back);

                // distant snow-lit ridges
                using (SolidBrush ridge = new SolidBrush(Color.FromArgb(76, 205, 230, 255)))
                {
                    g.FillPolygon(ridge, new PointF[]
                    {
                        new PointF(x + w * 0.28f, y + h * 0.37f), new PointF(x + w * 0.23f, y + h * 0.45f),
                        new PointF(x + w * 0.28f, y + h * 0.42f), new PointF(x + w * 0.31f, y + h * 0.45f), new PointF(x + w * 0.33f, y + h * 0.42f)
                    });
                    g.FillPolygon(ridge, new PointF[]
                    {
                        new PointF(x + w * 0.48f, y + h * 0.33f), new PointF(x + w * 0.42f, y + h * 0.43f),
                        new PointF(x + w * 0.48f, y + h * 0.40f), new PointF(x + w * 0.52f, y + h * 0.43f), new PointF(x + w * 0.54f, y + h * 0.40f)
                    });
                    g.FillPolygon(ridge, new PointF[]
                    {
                        new PointF(x + w * 0.71f, y + h * 0.39f), new PointF(x + w * 0.66f, y + h * 0.46f),
                        new PointF(x + w * 0.71f, y + h * 0.43f), new PointF(x + w * 0.74f, y + h * 0.46f), new PointF(x + w * 0.76f, y + h * 0.43f)
                    });
                }

                PointF[] mid = new PointF[]
                {
                    new PointF(x, y + h * 0.74f), new PointF(x + w * 0.10f, y + h * 0.60f),
                    new PointF(x + w * 0.22f, y + h * 0.69f), new PointF(x + w * 0.35f, y + h * 0.50f),
                    new PointF(x + w * 0.46f, y + h * 0.66f), new PointF(x + w * 0.58f, y + h * 0.55f),
                    new PointF(x + w * 0.70f, y + h * 0.69f), new PointF(x + w * 0.82f, y + h * 0.58f),
                    new PointF(x + w * 0.93f, y + h * 0.69f), new PointF(x + w, y + h * 0.60f),
                    new PointF(x + w, y + h), new PointF(x, y + h)
                };
                using (LinearGradientBrush mm = new LinearGradientBrush(new RectangleF(x, y + h * 0.45f, w, h * 0.55f),
                    Color.FromArgb(215, 36, 65, 116), Color.FromArgb(235, 18, 37, 72), 90f))
                    g.FillPolygon(mm, mid);

                PointF[] fore = new PointF[]
                {
                    new PointF(x, y + h * 0.88f), new PointF(x + w * 0.14f, y + h * 0.75f),
                    new PointF(x + w * 0.29f, y + h * 0.86f), new PointF(x + w * 0.44f, y + h * 0.71f),
                    new PointF(x + w * 0.58f, y + h * 0.84f), new PointF(x + w * 0.73f, y + h * 0.73f),
                    new PointF(x + w * 0.87f, y + h * 0.86f), new PointF(x + w, y + h * 0.76f),
                    new PointF(x + w, y + h), new PointF(x, y + h)
                };
                using (LinearGradientBrush fm = new LinearGradientBrush(new RectangleF(x, y + h * 0.65f, w, h * 0.35f),
                    Color.FromArgb(240, 14, 28, 58), Color.FromArgb(250, 8, 18, 40), 90f))
                    g.FillPolygon(fm, fore);

                // translucent mist bands
                using (SolidBrush mist = new SolidBrush(Color.FromArgb(26, 230, 242, 255)))
                {
                    g.FillEllipse(mist, x - w * 0.06f, y + h * 0.55f, w * 0.58f, h * 0.10f);
                    g.FillEllipse(mist, x + w * 0.42f, y + h * 0.64f, w * 0.66f, h * 0.11f);
                }

                // readable gradient behind central CTA
                using (LinearGradientBrush shade = new LinearGradientBrush(new RectangleF(x, y + h * 0.30f, w, h * 0.70f),
                    Color.FromArgb(0, 5, 14, 32), Color.FromArgb(100, 5, 14, 32), 90f))
                    g.FillRectangle(shade, x, y + h * 0.30f, w, h * 0.70f);
                using (SolidBrush vignette = new SolidBrush(Color.FromArgb(dark ? 42 : 20, 4, 12, 28)))
                    g.FillRectangle(vignette, x, y, w, h);
            }
            g.Restore(state);
        }

        private Image GetRemotePreviewImage(string id)
        {
            if (string.IsNullOrEmpty(id)) return null;
            PreviewThumbCache entry;
            if (!thumbCache.TryGetValue(id, out entry))
            {
                entry = new PreviewThumbCache();
                thumbCache[id] = entry;
            }
            int now = Environment.TickCount;
            if (entry.Scanned && unchecked((uint)(now - entry.ScanAt)) < 1500)
                return entry.Image;
            entry.ScanAt = now;
            entry.Scanned = true;

            string bestPath = "";
            DateTime bestStamp = DateTime.MinValue;
            try
            {
                string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "CrossDeskUU", "app", "data", "recent_servers");
                if (Directory.Exists(root))
                {
                    string[] servers = Directory.GetDirectories(root);
                    for (int i = 0; i < servers.Length; i++)
                    {
                        string p = Path.Combine(servers[i], "thumbnails", id + ".png");
                        try
                        {
                            if (!File.Exists(p)) continue;
                            DateTime stamp = File.GetLastWriteTimeUtc(p);
                            if (bestPath.Length == 0 || stamp > bestStamp)
                            {
                                bestPath = p;
                                bestStamp = stamp;
                            }
                        }
                        catch { }
                    }
                }
            }
            catch { }

            if (bestPath.Length == 0)
            {
                if (entry.Image != null)
                {
                    try { entry.Image.Dispose(); } catch { }
                    entry.Image = null;
                }
                entry.Path = "";
                entry.Stamp = DateTime.MinValue;
                return null;
            }
            if (entry.Image != null && entry.Path == bestPath && entry.Stamp == bestStamp)
                return entry.Image;
            try
            {
                Image loaded = null;
                using (FileStream fs = new FileStream(bestPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (Image tmp = Image.FromStream(fs))
                {
                    loaded = new Bitmap(tmp);
                }
                if (entry.Image != null) entry.Image.Dispose();
                entry.Image = loaded;
                entry.Path = bestPath;
                entry.Stamp = bestStamp;
                return entry.Image;
            }
            catch
            {
                if (entry.Image != null && entry.Path != bestPath)
                {
                    try { entry.Image.Dispose(); } catch { }
                    entry.Image = null;
                    entry.Path = "";
                    entry.Stamp = DateTime.MinValue;
                }
                return null;
            }
        }

        private void DisposeThumbCache()
        {
            foreach (KeyValuePair<string, PreviewThumbCache> pair in thumbCache)
            {
                try { if (pair.Value != null && pair.Value.Image != null) pair.Value.Image.Dispose(); } catch { }
            }
            thumbCache.Clear();
        }

        private void DrawCoverImage(Graphics g, Image img, RectangleF r)
        {
            float ia = (float)img.Width / (float)img.Height;
            float ra = r.Width / r.Height;
            RectangleF src;
            if (ia > ra)
            {
                float cw = (float)img.Height * ra;
                src = new RectangleF(((float)img.Width - cw) / 2f, 0f, cw, (float)img.Height);
            }
            else
            {
                float ch = (float)img.Width / ra;
                src = new RectangleF(0f, ((float)img.Height - ch) / 2f, (float)img.Width, ch);
            }
            g.DrawImage(img, r, src, GraphicsUnit.Pixel);
        }

        private void DrawRecentActionBar(Graphics g, RectangleF card, float barY, string selId)
        {
            float barH = card.Bottom - barY;
            float rightIconW = 58f;
            float segW = (card.Width - 16f - rightIconW) / 4f;
            string[] labels = new string[] { "文件传输", "观看模式", "终端", "端口映射" };
            string[] glyphs = new string[] { "\uE8B7", "\uE7F4", "\uE756", "\uE774" };
            for (int i = 0; i < 4; i++)
            {
                string key = "recent_act_" + i;
                RectangleF sr = new RectangleF(card.X + 8 + i * segW, barY + 7, segW - 4, barH - 14);
                bool hov = IsHover(key);
                if (hov) FillRound(g, sr, 9f, Hover);
                Color fg = hov ? Accent : TextSecondary;
                Font lf = UiFont(8.8f, false);
                float lw = TextW(g, labels[i], lf);
                float glyphW = 19f;
                float total = glyphW + 6 + lw;
                float sx = sr.X + (sr.Width - total) / 2f;
                Glyph(g, glyphs[i], IconFont(10.5f), new RectangleF(sx, sr.Y, glyphW, sr.Height), fg, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, labels[i], lf, new RectangleF(sx + glyphW + 6, sr.Y, lw + 6, sr.Height), fg, StringAlignment.Near, StringAlignment.Center, false);
                string label = labels[i];
                AddHit(sr, key, label + "（连接远程设备后可用）", delegate
                {
                    ShowToast(label + "：请先连接远程设备后使用", 0);
                    Invalidate();
                });
            }
            using (Pen dp = new Pen(Divider, 1f))
                g.DrawLine(dp, card.Right - 8 - rightIconW, barY + 18, card.Right - 8 - rightIconW, card.Bottom - 18);
            RectangleF qr = new RectangleF(card.Right - 8 - rightIconW, barY + 7, rightIconW - 4, barH - 14);
            bool qrHover = IsHover("recent_act_qr");
            if (qrHover) FillRound(g, qr, 9f, Hover);
            DrawQuadIcon(g, new RectangleF(qr.X + (qr.Width - 16) / 2f, qr.Y + (qr.Height - 16) / 2f, 16, 16), qrHover ? Accent : TextSecondary);
            AddHit(qr, "recent_act_qr", "复制设备 ID 分享给对方", delegate
            {
                if (!string.IsNullOrEmpty(selId))
                {
                    CopyToClipboard(selId);
                    ShowToast("已复制设备 ID", 1);
                }
                else ShowToast("请先选择或连接一台设备", 0);
                Invalidate();
            });
        }

        // ---------------- Page 4: settings ----------------
        private void RenderSettings(Graphics g, int cx, int cw, int h)
        {
            DrawPageIntro(g, cx, cw, "设置", "常规、安全、键盘快捷键、网络与公网服务端配置");

            string[] tabs = new string[] { "常规", "安全", "键盘", "网络", "公网服务端" };
            float tx = cx;
            for (int i = 0; i < tabs.Length; i++)
            {
                float tw = TextW(tabs[i], UiFont(9.4f, true)) + 22f;
                if (tw < 52f) tw = 52f;
                RectangleF tr = new RectangleF(tx, 128, tw, 30);
                bool active = settingsTab == i;
                string tk = "set_tab_" + i;
                bool hov = IsHover(tk);
                if (hov && !active) FillRound(g, tr, 8f, Hover);
                DrawStr(g, tabs[i], UiFont(9.4f, active), new RectangleF(tr.X, tr.Y, tr.Width, 26),
                    active ? Accent : (hov ? TextPrimary : TextSecondary), StringAlignment.Center, StringAlignment.Center, false);
                if (active)
                    FillRound(g, new RectangleF(tr.X + (tr.Width - 24) / 2f, tr.Bottom - 1, 24, 3), 1.5f, Accent);
                int tabIndex = i;
                AddHit(tr, tk, "切换到「" + tabs[i] + "」设置", delegate { SetSettingsTab(tabIndex); });
                tx += tw + 6;
            }
            if (settingsTab == 4)
            {
                RectangleF warnR = new RectangleF(cx + cw - 132, 70, 132, 34);
                bool wh = IsHover("srv_help_top");
                Color wbg = dark ? Color.FromArgb(wh ? 64 : 38, 255, 190, 70) : Color.FromArgb(wh ? 46 : 26, 240, 150, 20);
                FillRound(g, warnR, 9f, wbg);
                StrokeRound(g, new RectangleF(warnR.X + 0.5f, warnR.Y + 0.5f, warnR.Width - 1f, warnR.Height - 1f), 9f,
                    dark ? Color.FromArgb(120, 255, 190, 70) : Color.FromArgb(80, 230, 145, 20), 1f);
                Color wfg = dark ? Color.FromArgb(255, 210, 120) : Color.FromArgb(180, 102, 8);
                Glyph(g, "\uE7BA", IconFont(9.2f), new RectangleF(warnR.X + 9, warnR.Y, 22, warnR.Height), wfg, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, "填写说明", UiFont(8.8f, true), new RectangleF(warnR.X + 32, warnR.Y, warnR.Width - 38, warnR.Height), wfg);
                AddHit(warnR, "srv_help_top", "查看公网服务端配置填写说明", delegate { OpenServerHelp(); });
            }
            using (Pen linePen = new Pen(Divider, 1f))
                g.DrawLine(linePen, cx, 162, cx + cw, 162);

            float vpTop = 178f;
            float vpBottom = h - 46f;
            if (vpBottom <= vpTop) return;
            RectangleF vp = new RectangleF(cx, vpTop, cw, vpBottom - vpTop);
            settingsClipRect = vp;
            settingsClipping = true;
            GraphicsState state = g.Save();
            g.SetClip(vp, CombineMode.Intersect);
            float y = vpTop - settingsScroll;
            if (settingsTab == 0) y = RenderSettingsGeneral(g, cx, cw, y);
            else if (settingsTab == 1) y = RenderSettingsSecurity(g, cx, cw, y);
            else if (settingsTab == 2) y = RenderSettingsKeyboard(g, cx, cw, y);
            else if (settingsTab == 3) y = RenderSettingsNetwork(g, cx, cw, y);
            else y = RenderSettingsServer(g, cx, cw, y);
            g.Restore(state);
            settingsClipping = false;

            float contentH = y - vpTop + settingsScroll;
            settingsMaxScroll = (int)Math.Max(0, contentH - vp.Height + 1);
            if (settingsScroll > settingsMaxScroll) settingsScroll = settingsMaxScroll;
            if (settingsMaxScroll > 0)
            {
                float trackX = cx + cw - 4;
                float trackTop = vpTop + 4;
                float trackH = vp.Height - 8;
                FillRound(g, new RectangleF(trackX, trackTop, 3, trackH), 1.5f, Divider);
                float thumbH = Math.Max(28f, trackH * (vp.Height - 16) / (float)contentH);
                if (thumbH > trackH) thumbH = trackH;
                float thumbY = trackTop + (trackH - thumbH) * settingsScroll / (float)settingsMaxScroll;
                FillRound(g, new RectangleF(trackX, thumbY, 3, thumbH), 1.5f, dark ? Color.FromArgb(84, 108, 148) : Color.FromArgb(176, 193, 220));
            }
        }

        private void DrawSettingsCardHeader(Graphics g, RectangleF card, string icon, string title, string sub)
        {
            RectangleF ic = new RectangleF(card.X + 18, card.Y + 14, 30, 30);
            FillRound(g, ic, 8f, AccentSoft);
            Glyph(g, icon, IconFont(9.4f), ic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, title, UiFont(10.4f, true), new RectangleF(card.X + 58, card.Y + 11, card.Width - 220, 24), TextPrimary);
            if (!string.IsNullOrEmpty(sub))
                DrawStr(g, sub, UiFont(7.9f, false), new RectangleF(card.X + 58, card.Y + 32, card.Width - 220, 18), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
        }

        private void SettingsSwitchRow(Graphics g, RectangleF r, string key, string icon, string title, string sub, bool on, Action onClick)
        {
            bool hov = IsHover(key);
            if (hov) FillRound(g, r, 10f, Hover);
            RectangleF ic = new RectangleF(r.X + 14, r.Y + (r.Height - 28) / 2f, 28, 28);
            FillRound(g, ic, 7f, AccentSoft);
            Glyph(g, icon, IconFont(8.6f), ic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, title, UiFont(9.3f, false), new RectangleF(r.X + 52, r.Y + (r.Height - 38) / 2f, r.Width - 235, 21), TextPrimary);
            DrawStr(g, sub, UiFont(7.8f, false), new RectangleF(r.X + 52, r.Y + (r.Height - 38) / 2f + 19, r.Width - 235, 17), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            RectangleF sw = new RectangleF(r.Right - 16 - 44, r.Y + (r.Height - 22) / 2f, 44, 22);
            DrawStr(g, on ? "开" : "关", UiFont(8.1f, false), new RectangleF(sw.X - 29, r.Y, 24, r.Height), on ? Accent : TextMuted, StringAlignment.Far, StringAlignment.Center, false);
            DrawSwitch(g, sw, on);
            AddHit(r, key, title, onClick);
        }

        private void SettingsValueRow(Graphics g, RectangleF r, string key, string icon, string title, string sub, string value, Action onClick)
        {
            bool hov = IsHover(key);
            if (hov) FillRound(g, r, 10f, Hover);
            RectangleF ic = new RectangleF(r.X + 14, r.Y + (r.Height - 28) / 2f, 28, 28);
            FillRound(g, ic, 7f, AccentSoft);
            Glyph(g, icon, IconFont(8.6f), ic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, title, UiFont(9.3f, false), new RectangleF(r.X + 52, r.Y + (r.Height - 38) / 2f, r.Width - 260, 21), TextPrimary);
            DrawStr(g, sub, UiFont(7.8f, false), new RectangleF(r.X + 52, r.Y + (r.Height - 38) / 2f + 19, r.Width - 250, 17), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            float pillW = Math.Min(192f, Math.Max(128f, TextW(value, UiFont(8.3f, false)) + 44));
            RectangleF pill = new RectangleF(r.Right - 16 - pillW, r.Y + (r.Height - 32) / 2f, pillW, 32);
            FillRound(g, pill, 8f, hov ? AccentSoft : BgInput);
            StrokeRound(g, new RectangleF(pill.X + 0.5f, pill.Y + 0.5f, pill.Width - 1f, pill.Height - 1f), 8f, Border, 1f);
            DrawStr(g, value, UiFont(8.3f, false), new RectangleF(pill.X + 10, pill.Y, pill.Width - 34, pill.Height), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
            Glyph(g, "\uE70D", IconFont(6.5f), new RectangleF(pill.Right - 24, pill.Y, 18, pill.Height), TextMuted, StringAlignment.Center, StringAlignment.Center);
            AddHit(r, key, title + "（点击切换）", onClick);
        }

        private float RenderSettingsGeneral(Graphics g, int cx, int cw, float y)
        {
            // Theme card
            RectangleF ac = new RectangleF(cx, y, cw, 178);
            DrawCard(g, ac, 14f);
            DrawSettingsCardHeader(g, ac, "\uE790", "外观主题", "选择界面皮肤，切换后立即生效并自动记住");
            float tileGap = 14f;
            float tileW = (ac.Width - 36f - tileGap) / 2f;
            RectangleF tLight = new RectangleF(ac.X + 18, ac.Y + 58, tileW, 104);
            RectangleF tDark = new RectangleF(tLight.Right + tileGap, tLight.Y, tileW, tLight.Height);
            DrawThemeTile(g, tLight, false, !dark, "theme_light", "浅色界面 · 明亮清爽，适合白天办公");
            DrawThemeTile(g, tDark, true, dark, "theme_dark", "深色界面 · 低调护眼，适合夜间使用");
            y = ac.Bottom + 14;

            // Remote assist card
            RectangleF rc = new RectangleF(cx, y, cw, 54 + 3 * 46 + 8);
            DrawCard(g, rc, 14f);
            DrawSettingsCardHeader(g, rc, "\uE72E", "远程协助", "控制本机是否可被协助，以及连接时的辅助能力");
            float ry = rc.Y + 54;
            SettingsSwitchRow(g, new RectangleF(rc.X + 12, ry, rc.Width - 24, 46), "set_auto", "\uE7E8", "启动时自动开启本机协助", "打开客户端后自动上线，等待对方连接", allowAssist, delegate { ToggleAllowAssist(); });
            SettingsSwitchRow(g, new RectangleF(rc.X + 12, ry + 46, rc.Width - 24, 46), "set_showpwd", "\uE72E", "在界面中显示本机验证码", "关闭后验证码以圆点显示，点击眼睛临时查看", settings.ShowPassword, delegate { ToggleShowPassword(); });
            SettingsSwitchRow(g, new RectangleF(rc.X + 12, ry + 92, rc.Width - 24, 46), "set_clipdetect", "\uE8C8", "远程协助剪贴板识别", "开启后，检测到剪贴板中的邀请协助信息会快速填入", settings.ClipboardDetect, delegate { ToggleClipboardDetect(); });
            y = rc.Bottom + 14;

            // General options card
            RectangleF gc = new RectangleF(cx, y, cw, 400);
            DrawCard(g, gc, 14f);
            DrawSettingsCardHeader(g, gc, "\uE713", "常规", "启动、电源、更新、文件传输与关闭窗口行为");
            float gy = gc.Y + 54;
            SettingsSwitchRow(g, new RectangleF(gc.X + 12, gy, gc.Width - 24, 46), "set_autostart", "\uE7E8", "开机自动启动", "登录 Windows 后自动启动 CrossDesk 客户端", settings.AutoStart, delegate { ToggleAutoStart(); });
            RectangleF wolRow = new RectangleF(gc.X + 12, gy + 46, gc.Width - 24, 46);
            SettingsSwitchRow(g, wolRow, "set_wol", "\uE945", "允许通过远程开机启动", "需主板和路由器支持网络唤醒，点击查看本机配置", settings.WakeOnLan, delegate { ToggleWakeOnLan(); });
            RectangleF wolLink = new RectangleF(wolRow.Right - 174, wolRow.Y + 9, 66, 28);
            DrawStr(g, "开始协助", UiFont(8.0f, true), wolLink, Accent, StringAlignment.Center, StringAlignment.Center, false);
            AddHit(wolLink, "set_wol_help", "查看远程开机协助配置说明与本机网卡信息", delegate { OpenWakeHelp(); });
            SettingsSwitchRow(g, new RectangleF(gc.X + 12, gy + 92, gc.Width - 24, 46), "set_keepawake", "\uE708", "防止电脑休眠", "强烈推荐开启，避免远程连接过程中电脑自动休眠断线", settings.KeepAwake, delegate { ToggleKeepAwake(); });
            SettingsSwitchRow(g, new RectangleF(gc.X + 12, gy + 138, gc.Width - 24, 46), "set_autoupdate", "\uE72C", "自动更新", "开启后会在电脑闲时自动检测并更新，避免打扰（电脑休眠时无法更新）", settings.AutoUpdate, delegate { ToggleAutoUpdate(); });
            SettingsSwitchRow(g, new RectangleF(gc.X + 12, gy + 184, gc.Width - 24, 46), "set_dragfloat", "\uE8B7", "被控时拖拽文件显示发送浮窗", "拖拽文件到远程窗口时显示发送浮窗，松开即可发送", settings.DragFileFloat, delegate { ToggleDragFileFloat(); });

            // transfer path row
            RectangleF pr = new RectangleF(gc.X + 12, gy + 232, gc.Width - 24, 54);
            bool ph = IsHover("set_transfer_edit");
            if (ph) FillRound(g, pr, 10f, Hover);
            RectangleF pic = new RectangleF(pr.X + 14, pr.Y + 13, 28, 28);
            FillRound(g, pic, 7f, AccentSoft);
            Glyph(g, "\uE8B7", IconFont(8.6f), pic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "移动设备传输文件存储路径", UiFont(9.3f, false), new RectangleF(pr.X + 52, pr.Y + 6, pr.Width - 230, 21), TextPrimary);
            DrawStr(g, strings_NotNull(settings.TransferPath), UiFont(7.8f, false), new RectangleF(pr.X + 52, pr.Y + 26, pr.Width - 230, 17), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            RectangleF folderBtn = new RectangleF(pr.Right - 16 - 30, pr.Y + 12, 30, 30);
            RectangleF editBtn = new RectangleF(folderBtn.X - 8 - 30, pr.Y + 12, 30, 30);
            bool eh = IsHover("set_transfer_edit");
            bool fh = IsHover("set_transfer_dir");
            FillRound(g, editBtn, 7f, eh ? AccentSoft : Color.FromArgb(dark ? 14 : 8, 100, 150, 240));
            Glyph(g, "\uE70F", IconFont(8.2f), editBtn, eh ? Accent : TextMuted, StringAlignment.Center, StringAlignment.Center);
            FillRound(g, folderBtn, 7f, fh ? AccentSoft : Color.FromArgb(dark ? 14 : 8, 100, 150, 240));
            Glyph(g, "\uE8B7", IconFont(8.4f), folderBtn, fh ? Accent : TextMuted, StringAlignment.Center, StringAlignment.Center);
            AddHit(editBtn, "set_transfer_edit", "编辑存储路径", delegate { OpenPathEdit("transfer"); });
            AddHit(folderBtn, "set_transfer_dir", "选择存储文件夹", delegate { ChooseTransferFolder(); });

            SettingsValueRow(g, new RectangleF(gc.X + 12, gy + 288, gc.Width - 24, 46), "set_closeaction", "\uE711", "关闭窗口时", "点击右侧选项切换关闭行为", CloseActionLabel(settings.CloseAction), delegate { CycleCloseAction(); });
            y = gc.Bottom + 14;

            // About card
            RectangleF about = new RectangleF(cx, y, cw, 94);
            DrawCard(g, about, 14f);
            DrawLogoSquare(g, new RectangleF(about.X + 26, about.Y + 25, 42, 42));
            DrawStr(g, "CrossDesk 客户端 v" + EngineHost.ClientVersion, UiFont(10.8f, true), new RectangleF(about.X + 82, about.Y + 14, 360, 24), TextPrimary);
            DrawStr(g, "基于开源 CrossDesk v1.7.13 · 当前服务器 " + host.ServerAddress, UiFont(8.2f, false), new RectangleF(about.X + 82, about.Y + 37, 500, 20), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            bool updating = updateState == "checking" || updateState == "downloading" || updateState == "applying";
            string infoLine = updateMessage.Length > 0 ? updateMessage : "Windows 11 Fluent 风格 · 日夜双皮肤";
            Color infoCol = updateState == "error" ? Danger : (updateState == "latest" ? Success : TextMuted);
            DrawStr(g, infoLine, UiFont(7.8f, false), new RectangleF(about.X + 82, about.Y + 57, 480, 18), infoCol, StringAlignment.Near, StringAlignment.Center, true);
            RectangleF homeR = new RectangleF(about.Right - 26 - 86, about.Y + 31, 86, 34);
            RectangleF updateR = new RectangleF(homeR.X - 8 - 100, about.Y + 31, 100, 34);
            string updateLabel = "一键更新";
            if (updateState == "checking") updateLabel = "检查中…";
            else if (updateState == "downloading") updateLabel = "更新中…";
            else if (updateState == "applying") updateLabel = "即将重启";
            Button(g, updateR, updateLabel, 0, "about_update", !updating, "检查服务器并一键更新到最新客户端版本", delegate { StartOneClickUpdate(); });
            Button(g, homeR, "项目主页", 2, "about_home", true, "打开 CrossDesk GitHub 项目主页", delegate { OpenProjectHome(); });
            return about.Bottom + 12;
        }

        private static string strings_NotNull(string s)
        {
            return string.IsNullOrEmpty(s) ? AppSettings.DefaultTransferPath : s;
        }

        private float RenderSettingsSecurity(Graphics g, int cx, int cw, float y)
        {
            RectangleF card = new RectangleF(cx, y, cw, 54 + 7 * 48 + 10);
            DrawCard(g, card, 14f);
            DrawSettingsCardHeader(g, card, "\uE72E", "远控安全", "隐私屏保、连接锁定与传输加密，保存后重启远程引擎生效");
            float ry = card.Y + 54;
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry, card.Width - 24, 48), "sec_privacy", "\uE72E", "被控时启用隐私屏保", "远程协助期间隐藏被控端真实屏幕内容，保护隐私", settings.PrivacyScreen, delegate { ToggleSecurityPref(0); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 48, card.Width - 24, 48), "sec_privacy_black", "\uE7F4", "隐私屏保时黑屏显示", "关闭后使用隐私遮罩图，开启后直接黑屏", settings.PrivacyBlack, delegate { ToggleSecurityPref(1); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 96, card.Width - 24, 48), "sec_local_unlock", "\uE785", "允许在被控端本地解锁", "被控过程中允许本机键盘/鼠标直接解除隐私屏保", settings.PrivacyLocalUnlock, delegate { ToggleSecurityPref(2); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 144, card.Width - 24, 48), "sec_lock", "\uE72E", "远程结束时自动锁定被控端", "断开远程会话后自动锁屏，防止离开后他人使用", settings.LockOnDisconnect, delegate { ToggleSecurityPref(3); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 192, card.Width - 24, 48), "sec_trusted", "\uE8D7", "仅允许受信任设备连接", "开启后只接受已信任设备发起的连接请求", settings.TrustedOnly, delegate { ToggleSecurityPref(4); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 240, card.Width - 24, 48), "sec_srtp", "\uE72E", "启用端到端传输加密（SRTP）", "加密音视频与数据通道，推荐保持开启", settings.EnableSrtp, delegate { ToggleSecurityPref(5); });
            SettingsSwitchRow(g, new RectangleF(card.X + 12, ry + 288, card.Width - 24, 48), "sec_mute", "\uE74F", "被控时静音运行", "被控端本地不播放远程会话声音，避免重复回音", settings.MuteLocalAudio, delegate { ToggleSecurityPref(6); });
            y = card.Bottom + 14;

            RectangleF tip = new RectangleF(cx, y, cw, 88);
            DrawCard(g, tip, 14f);
            RectangleF ic = new RectangleF(tip.X + 20, tip.Y + 24, 34, 34);
            FillRound(g, ic, 9f, dark ? Color.FromArgb(40, 255, 190, 70) : Color.FromArgb(30, 235, 150, 20));
            Glyph(g, "\uE7BA", IconFont(10f), ic, Warning, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "安全选项会写入官方引擎配置文件", UiFont(9.4f, true), new RectangleF(tip.X + 66, tip.Y + 18, tip.Width - 260, 22), TextPrimary);
            DrawStr(g, "已经连接远程时，修改隐私屏保、加密等选项需要重启引擎才会实际生效。", UiFont(8.1f, false), new RectangleF(tip.X + 66, tip.Y + 42, tip.Width - 260, 20), TextSecondary);
            Button(g, new RectangleF(tip.Right - 130, tip.Y + 26, 108, 36), "重启引擎", 0, "sec_restart", true, "重启远程引擎并应用安全配置", delegate { RestartEngineNow(); });
            return tip.Bottom + 12;
        }

        private void DrawShortcutChips(Graphics g, string combo, float rightLimit, RectangleF row)
        {
            Font cf = UiFont(7.8f, true);
            if (string.IsNullOrEmpty(combo))
            {
                DrawStr(g, "未设置", UiFont(8.0f, false), new RectangleF(rightLimit - 70, row.Y, 70, row.Height), TextMuted, StringAlignment.Far, StringAlignment.Center, false);
                return;
            }
            string[] parts = combo.Split('+');
            float total = 0f;
            float[] widths = new float[parts.Length];
            for (int i = 0; i < parts.Length; i++)
            {
                widths[i] = TextW(parts[i], cf) + 16f;
                if (widths[i] < 30f) widths[i] = 30f;
                total += widths[i] + (i > 0 ? 6f : 0f);
            }
            float x = rightLimit - total;
            for (int i = 0; i < parts.Length; i++)
            {
                RectangleF chip = new RectangleF(x, row.Y + (row.Height - 24) / 2f, widths[i], 24);
                FillRound(g, chip, 6f, dark ? Color.FromArgb(34, 78, 148) : Color.FromArgb(232, 241, 255));
                StrokeRound(g, new RectangleF(chip.X + 0.5f, chip.Y + 0.5f, chip.Width - 1f, chip.Height - 1f), 6f,
                    dark ? Color.FromArgb(62, 110, 188) : Color.FromArgb(190, 214, 250), 1f);
                DrawStr(g, parts[i], cf, chip, Accent, StringAlignment.Center, StringAlignment.Center, false);
                x += widths[i] + 6f;
            }
        }

        private float RenderSettingsKeyboard(Graphics g, int cx, int cw, float y)
        {
            RectangleF card = new RectangleF(cx, y, cw, 62 + ShortcutCatalog.Items.Count * 43 + 12);
            DrawCard(g, card, 14f);
            DrawSettingsCardHeader(g, card, "\uE765", "功能快捷键", "按下以下快捷键时，仅在本地触发对应功能，不会发送到被控端。");
            Button(g, new RectangleF(card.Right - 150, card.Y + 16, 132, 32), "还原默认按键", 1, "sc_reset", true, "恢复所有功能快捷键为 UU 远程默认值", delegate { ResetShortcutDefaults(); });
            float ry = card.Y + 62;
            for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
            {
                ShortcutItem it = ShortcutCatalog.Items[i];
                RectangleF row = new RectangleF(card.X + 12, ry + i * 43, card.Width - 24, 43);
                string key = "set_sc_" + it.Id;
                bool hov = IsHover(key);
                if (hov) FillRound(g, row, 8f, Hover);
                DrawStr(g, it.Label, UiFont(9.1f, false), new RectangleF(row.X + 16, row.Y, row.Width - 250, row.Height), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
                string combo = settings.Shortcuts.ContainsKey(it.Id) ? (settings.Shortcuts[it.Id] ?? "") : "";
                DrawShortcutChips(g, combo, row.Right - 52, row);
                RectangleF pen = new RectangleF(row.Right - 40, row.Y + 7, 28, 28);
                FillRound(g, pen, 7f, hov ? AccentSoft : Color.FromArgb(dark ? 14 : 8, 100, 150, 240));
                Glyph(g, "\uE70F", IconFont(8.2f), pen, hov ? Accent : TextMuted, StringAlignment.Center, StringAlignment.Center);
                string sid = it.Id;
                AddHit(row, key, "点击修改「" + it.Label + "」快捷键", delegate { OpenShortcutDialog(sid); });
            }
            y = card.Bottom + 14;

            RectangleF mac = new RectangleF(cx, y, cw, 62 + 3 * 44 + 10);
            DrawCard(g, mac, 14f);
            DrawSettingsCardHeader(g, mac, "\uE765", "远控 macOS 按键映射", "控制 Windows 的 Win / Alt / Ctrl 键在远控 macOS 时映射到哪个按键");
            Button(g, new RectangleF(mac.Right - 150, mac.Y + 16, 132, 32), "还原默认按键", 1, "mac_reset", true, "恢复默认 macOS 按键映射", delegate { ResetMacMappingDefaults(); });
            float my = mac.Y + 62;
            SettingsValueRow(g, new RectangleF(mac.X + 12, my, mac.Width - 24, 44), "set_mac_0", "\uE765", "Win 键", "Windows 徽标键对应的 macOS 按键", MacMapLabel(settings.MacWin), delegate { CycleMacMapping(0); });
            SettingsValueRow(g, new RectangleF(mac.X + 12, my + 44, mac.Width - 24, 44), "set_mac_1", "\uE765", "Alt 键", "Windows Alt 键对应的 macOS 按键", MacMapLabel(settings.MacAlt), delegate { CycleMacMapping(1); });
            SettingsValueRow(g, new RectangleF(mac.X + 12, my + 88, mac.Width - 24, 44), "set_mac_2", "\uE765", "Ctrl 键", "Windows Ctrl 键对应的 macOS 按键", MacMapLabel(settings.MacCtrl), delegate { CycleMacMapping(2); });
            return mac.Bottom + 12;
        }

        private float RenderSettingsNetwork(Graphics g, int cx, int cw, float y)
        {
            RectangleF status = new RectangleF(cx, y, cw, 112);
            DrawCard(g, status, 14f);
            DrawSettingsCardHeader(g, status, "\uE774", "网络状态", "当前远程协助引擎与服务器连通情况");
            float sy = status.Y + 62;
            float colW = (status.Width - 48) / 4f;
            string[] labels = new string[] { "引擎状态", "当前服务器", "连通性", "TURN 模式" };
            string stText = engineState == "online" ? "在线" : engineState == "starting" ? "连接中" : engineState == "paused" ? "已暂停" : (string.IsNullOrEmpty(engineState) ? "准备中" : engineState);
            string latText = testingServer ? "测试中…" : (serverLatencyMs >= 0 ? serverLatencyMs + " ms" : "未测试");
            string[] vals = new string[] { stText, host.ServerAddress, latText, TurnModeLabel(settings.TurnMode) };
            for (int i = 0; i < 4; i++)
            {
                float sx = status.X + 24 + i * colW;
                DrawStr(g, labels[i], UiFont(7.7f, false), new RectangleF(sx, sy, colW - 10, 17), TextMuted);
                DrawStr(g, vals[i], UiFont(9.1f, true), new RectangleF(sx, sy + 17, colW - 10, 22), i == 0 && engineState == "online" ? Success : TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
            }
            Button(g, new RectangleF(status.Right - 232, status.Y + 14, 104, 32), testingServer ? "测试中…" : "测试连通性", 1, "net_test", !testingServer, "测试当前信令服务器 TCP 连通性", delegate { TestServerConnectivity(); });
            Button(g, new RectangleF(status.Right - 120, status.Y + 14, 100, 32), "重启引擎", 1, "net_restart", true, "重启远程引擎并应用网络配置", delegate { RestartEngineNow(); });
            y = status.Bottom + 14;

            RectangleF conn = new RectangleF(cx, y, cw, 54 + 5 * 48 + 10);
            DrawCard(g, conn, 14f);
            DrawSettingsCardHeader(g, conn, "\uE774", "连接偏好", "调整 NAT 穿透、中继与码率策略，保存后重启引擎生效");
            float cy = conn.Y + 54;
            SettingsSwitchRow(g, new RectangleF(conn.X + 12, cy, conn.Width - 24, 48), "net_turn", "\uE774", "启用 TURN 中继", "内网或复杂网络下通过中继转发，提升连接成功率", settings.TurnEnabled, delegate { ToggleNetworkPref(0); });
            SettingsValueRow(g, new RectangleF(conn.X + 12, cy + 48, conn.Width - 24, 48), "net_turnmode", "\uE72C", "TURN 传输模式", "自动优先直连，失败时按所选协议走中继", TurnModeLabel(settings.TurnMode), delegate { CycleTurnMode(); });
            SettingsSwitchRow(g, new RectangleF(conn.X + 12, cy + 96, conn.Width - 24, 48), "net_direct", "\uE774", "优先使用 IP 直连", "同一局域网或可直连时优先走点对点连接，延迟更低", settings.IpDirect, delegate { ToggleNetworkPref(1); });
            SettingsSwitchRow(g, new RectangleF(conn.X + 12, cy + 144, conn.Width - 24, 48), "net_directonly", "\uE72E", "仅允许 IP 直连", "开启后禁止中继转发，仅使用点对点直连（可能降低连通率）", settings.IpDirectOnly, delegate { ToggleNetworkPref(2); });
            SettingsSwitchRow(g, new RectangleF(conn.X + 12, cy + 192, conn.Width - 24, 48), "net_rate", "\uE945", "实时码率自适应", "根据网络状况动态调整画质码率，减少卡顿和花屏", settings.RealtimeRate, delegate { ToggleNetworkPref(3); });
            y = conn.Bottom + 14;

            RectangleF proxy = new RectangleF(cx, y, cw, 54 + 2 * 50 + 10);
            DrawCard(g, proxy, 14f);
            DrawSettingsCardHeader(g, proxy, "\uE774", "网络代理", "需要经过代理访问信令服务器时配置，重启引擎后生效");
            float py = proxy.Y + 54;
            SettingsValueRow(g, new RectangleF(proxy.X + 12, py, proxy.Width - 24, 50), "net_proxymode", "\uE774", "代理模式", "选择连接信令服务器使用的代理方式", ProxyModeLabel(settings.ProxyMode), delegate { CycleProxyMode(); });
            RectangleF pxy = new RectangleF(proxy.X + 12, py + 50, proxy.Width - 24, 50);
            bool pxh = IsHover("net_proxyurl");
            if (pxh) FillRound(g, pxy, 10f, Hover);
            RectangleF pic = new RectangleF(pxy.X + 14, pxy.Y + 11, 28, 28);
            FillRound(g, pic, 7f, AccentSoft);
            Glyph(g, "\uE774", IconFont(8.6f), pic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "代理地址", UiFont(9.3f, false), new RectangleF(pxy.X + 52, pxy.Y + 5, 220, 21), TextPrimary);
            string pv = string.IsNullOrEmpty(settings.ProxyUrl) ? "未配置（HTTP 如 http://127.0.0.1:7890，SOCKS5 如 socks5://127.0.0.1:1080）" : settings.ProxyUrl;
            DrawStr(g, pv, UiFont(8.0f, false), new RectangleF(pxy.X + 52, pxy.Y + 25, pxy.Width - 280, 17), string.IsNullOrEmpty(settings.ProxyUrl) ? TextMuted : TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            RectangleF pedit = new RectangleF(pxy.Right - 46, pxy.Y + 11, 28, 28);
            FillRound(g, pedit, 7f, pxh ? AccentSoft : Color.FromArgb(dark ? 14 : 8, 100, 150, 240));
            Glyph(g, "\uE70F", IconFont(8.2f), pedit, pxh ? Accent : TextMuted, StringAlignment.Center, StringAlignment.Center);
            AddHit(pxy, "net_proxyurl", "编辑代理地址", delegate { OpenPathEdit("proxy"); });
            return proxy.Bottom + 12;
        }

        private float RenderSettingsServer(Graphics g, int cx, int cw, float y)
        {
            // Card A: server & update config
            RectangleF a = new RectangleF(cx, y, cw, 276);
            DrawCard(g, a, 14f);
            RectangleF aic = new RectangleF(a.X + 18, a.Y + 12, 30, 30);
            FillRound(g, aic, 8f, AccentSoft);
            Glyph(g, "\uE774", IconFont(9.4f), aic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "公网服务端配置", UiFont(10.4f, true), new RectangleF(a.X + 58, a.Y + 9, 260, 24), TextPrimary);
            DrawStr(g, "配置信令服务器、客户端更新清单与 TURN 中继模式；填写前可点击右上角 ⚠ “填写说明”", UiFont(7.9f, false), new RectangleF(a.X + 58, a.Y + 30, a.Width - 80, 18), TextMuted, StringAlignment.Near, StringAlignment.Center, true);

            DrawStr(g, "信令服务器地址", UiFont(8.5f, true), new RectangleF(a.X + 24, a.Y + 64, 220, 20), TextSecondary);
            RectangleF hostBg = new RectangleF(a.X + 24, a.Y + 86, a.Width - 48, 42);
            FillRound(g, hostBg, 9f, BgInput);
            StrokeRound(g, new RectangleF(hostBg.X + 0.5f, hostBg.Y + 0.5f, hostBg.Width - 1f, hostBg.Height - 1f), 9f, Border, 1f);
            DrawStr(g, "示例：your-server.example.com:28080 或 public（不要填写 http://）", UiFont(7.6f, false), new RectangleF(a.X + a.Width - 360, a.Y + 66, 336, 18), TextMuted, StringAlignment.Far, StringAlignment.Center, false);

            DrawStr(g, "客户端更新清单地址（latest.json）", UiFont(8.5f, true), new RectangleF(a.X + 24, a.Y + 136, 320, 20), TextSecondary);
            RectangleF updBg = new RectangleF(a.X + 24, a.Y + 158, a.Width - 48, 42);
            FillRound(g, updBg, 9f, BgInput);
            StrokeRound(g, new RectangleF(updBg.X + 0.5f, updBg.Y + 0.5f, updBg.Width - 1f, updBg.Height - 1f), 9f, Border, 1f);

            DrawStr(g, "TURN 中继模式", UiFont(8.5f, true), new RectangleF(a.X + 24, a.Y + 210, 200, 20), TextSecondary);
            RectangleF turnR = new RectangleF(a.X + 24, a.Y + 232, 220, 36);
            bool th = IsHover("srv_turn");
            FillRound(g, turnR, 8f, th ? AccentSoft : BgInput);
            StrokeRound(g, new RectangleF(turnR.X + 0.5f, turnR.Y + 0.5f, turnR.Width - 1f, turnR.Height - 1f), 8f, th ? Accent : Border, 1f);
            DrawStr(g, TurnModeLabel(settings.TurnMode), UiFont(8.6f, false), new RectangleF(turnR.X + 12, turnR.Y, turnR.Width - 40, turnR.Height), TextPrimary);
            Glyph(g, "\uE70D", IconFont(6.6f), new RectangleF(turnR.Right - 26, turnR.Y, 18, turnR.Height), TextMuted, StringAlignment.Center, StringAlignment.Center);
            AddHit(turnR, "srv_turn", "切换 TURN 中继模式", delegate { CycleTurnMode(); });
            DrawStr(g, "自动模式会优先直连，失败后按 UDP → TCP → 中继顺序尝试；修改后需重启引擎生效。", UiFont(7.7f, false), new RectangleF(turnR.Right + 14, a.Y + 232, a.Width - (turnR.Right - a.X) - 40, 36), TextMuted, StringAlignment.Near, StringAlignment.Center, true);

            // Card B: custom certificate
            RectangleF b = new RectangleF(cx, y + 290, cw, 110);
            DrawCard(g, b, 14f);
            RectangleF bic = new RectangleF(b.X + 18, b.Y + 12, 30, 30);
            FillRound(g, bic, 8f, AccentSoft);
            Glyph(g, "\uE72E", IconFont(9.4f), bic, Accent, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "服务端根证书", UiFont(10.1f, true), new RectangleF(b.X + 58, b.Y + 9, 240, 24), TextPrimary);
            DrawStr(g, "使用自签名证书时选择服务端 CA 证书文件（.cer / .crt / .pem）；留空则使用内置 root.cer。", UiFont(7.9f, false), new RectangleF(b.X + 58, b.Y + 31, b.Width - 80, 18), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            RectangleF certBg = new RectangleF(b.X + 24, b.Y + 58, b.Width - 48, 42);
            FillRound(g, certBg, 9f, BgInput);
            StrokeRound(g, new RectangleF(certBg.X + 0.5f, certBg.Y + 0.5f, certBg.Width - 1f, certBg.Height - 1f), 9f, Border, 1f);
            Button(g, new RectangleF(b.Right - 24 - 90, b.Y + 61, 90, 36), "选择证书…", 1, "srv_cert_browse", true, "选择本机 .cer 根证书文件", delegate { BrowseCertFile(); });

            // Card C: current effective config
            RectangleF c = new RectangleF(cx, y + 414, cw, 122);
            DrawCard(g, c, 14f);
            DrawStr(g, "当前生效配置", UiFont(9.8f, true), new RectangleF(c.X + 24, c.Y + 10, 240, 22), TextPrimary);
            DrawStr(g, "信令服务器：" + host.ServerAddress + "  ·  TURN：" + TurnModeLabel(settings.TurnMode) + "  ·  引擎：" + (engineState == "online" ? "在线" : engineState), UiFont(8.1f, false), new RectangleF(c.X + 24, c.Y + 36, c.Width - 48, 20), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "更新清单：" + host.CurrentUpdateManifestUrl, UiFont(8.1f, false), new RectangleF(c.X + 24, c.Y + 58, c.Width - 48, 20), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "根证书：" + (string.IsNullOrEmpty(settings.CertPath) ? "内置 root.cer" : settings.CertPath), UiFont(8.1f, false), new RectangleF(c.X + 24, c.Y + 80, c.Width - 48, 20), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "配置保存后自动重启远程引擎；正在被远程控制时配置生效会有短暂中断。", UiFont(7.7f, false), new RectangleF(c.X + 24, c.Y + 100, c.Width - 48, 18), TextMuted, StringAlignment.Near, StringAlignment.Center, true);

            // Action buttons
            float by = y + 550;
            Button(g, new RectangleF(cx, by, 128, 40), "保存并应用", 0, "srv_save", true, "校验并保存公网服务端配置，然后重启远程引擎", delegate { SavePublicServerConfig(); });
            Button(g, new RectangleF(cx + 140, by, 108, 40), "恢复默认", 1, "srv_reset", true, "填入默认服务器配置", delegate { ResetServerDefaults(); });
            Button(g, new RectangleF(cx + 260, by, 112, 40), testingServer ? "测试中…" : "测试连接", 1, "srv_test", !testingServer, "测试信令服务器 TCP 连通性", delegate { TestServerConnectivity(); });
            RectangleF warnB = new RectangleF(cx + 384, by, 132, 40);
            bool wbh = IsHover("srv_help_btn");
            Color wbg = dark ? Color.FromArgb(wbh ? 66 : 38, 255, 190, 70) : Color.FromArgb(wbh ? 48 : 26, 240, 150, 20);
            FillRound(g, warnB, 10f, wbg);
            StrokeRound(g, new RectangleF(warnB.X + 0.5f, warnB.Y + 0.5f, warnB.Width - 1f, warnB.Height - 1f), 10f,
                dark ? Color.FromArgb(130, 255, 190, 70) : Color.FromArgb(92, 230, 145, 20), 1f);
            Color wfg = dark ? Color.FromArgb(255, 214, 130) : Color.FromArgb(176, 98, 6);
            Glyph(g, "\uE7BA", IconFont(9.2f), new RectangleF(warnB.X + 10, warnB.Y, 22, warnB.Height), wfg, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "填写说明", UiFont(8.8f, true), new RectangleF(warnB.X + 34, warnB.Y, warnB.Width - 40, warnB.Height), wfg);
            AddHit(warnB, "srv_help_btn", "查看公网服务端配置填写说明", delegate { OpenServerHelp(); });
            return by + 44;
        }

        private void DrawThemeTile(Graphics g, RectangleF r, bool previewDark, bool selected, string key, string desc)
        {
            bool hov = IsHover(key);
            Color fill = selected ? AccentSoft : (hov ? Hover : BgInput);
            FillRound(g, r, 12f, fill);
            StrokeRound(g, new RectangleF(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f), 12f, selected ? Accent : Border, selected ? 1.8f : 1f);
            RectangleF pv = new RectangleF(r.X + 16, r.Y + 15, 116, 80);
            DrawMiniPreview(g, pv, previewDark);
            float tx = pv.Right + 16;
            float tw = r.Width - (tx - r.X) - 44;
            string title = previewDark ? "深夜模式" : "浅色模式";
            DrawStr(g, title, UiFont(10.6f, true), new RectangleF(tx, r.Y + 18, tw, 24), TextPrimary);
            DrawStr(g, desc, UiFont(7.9f, false), new RectangleF(tx, r.Y + 44, tw + 10, 32), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            if (selected)
            {
                DrawStr(g, "当前使用", UiFont(8.0f, true), new RectangleF(tx, r.Y + 80, 100, 18), Accent);
                RectangleF check = new RectangleF(r.Right - 29, r.Y + 16, 20, 20);
                FillRound(g, check, 10f, Accent);
                Glyph(g, "\uE73E", IconFont(7.8f), check, Color.White, StringAlignment.Center, StringAlignment.Center);
            }
            else
            {
                RectangleF ring = new RectangleF(r.Right - 29, r.Y + 16, 20, 20);
                using (Pen p = new Pen(Border, 1.5f)) { using (GraphicsPath gp = RoundRectPath(ring, 10f)) g.DrawPath(p, gp); }
            }
            AddHit(r, key, previewDark ? "切换到深色皮肤" : "切换到浅色皮肤", previewDark ? (Action)delegate { SetTheme(true); } : delegate { SetTheme(false); });
        }

        private void DrawMiniPreview(Graphics g, RectangleF r, bool previewDark)
        {
            using (GraphicsPath clip = RoundRectPath(r, 8f))
            {
                GraphicsState state = g.Save();
                g.SetClip(clip, CombineMode.Intersect);
                Color bg = previewDark ? Color.FromArgb(13, 20, 32) : Color.FromArgb(245, 248, 252);
                Color side = previewDark ? Color.FromArgb(17, 25, 39) : Color.White;
                Color card = previewDark ? Color.FromArgb(24, 35, 53) : Color.White;
                Color line = previewDark ? Color.FromArgb(52, 68, 96) : Color.FromArgb(214, 226, 243);
                using (SolidBrush b = new SolidBrush(bg)) g.FillRectangle(b, r);
                using (SolidBrush b = new SolidBrush(side)) g.FillRectangle(b, r.X, r.Y, r.Width * 0.27f, r.Height);
                using (SolidBrush b = new SolidBrush(Color.FromArgb(40, 120, 245))) g.FillEllipse(b, r.X + 6, r.Y + 7, 8, 8);
                using (SolidBrush b = new SolidBrush(line)) g.FillRectangle(b, r.X + 6, r.Y + 24, 18, 4);
                using (SolidBrush b = new SolidBrush(Color.FromArgb(40, 120, 245)))
                {
                    using (GraphicsPath ap = RoundRectPath(new RectangleF(r.X + 4, r.Y + 34, 23, 7), 3f)) g.FillPath(b, ap);
                }
                using (SolidBrush b = new SolidBrush(line)) g.FillRectangle(b, r.X + 6, r.Y + 48, 16, 4);
                using (SolidBrush b = new SolidBrush(card))
                {
                    using (GraphicsPath p1 = RoundRectPath(new RectangleF(r.X + 38, r.Y + 12, r.Width - 48, 24), 5f)) g.FillPath(b, p1);
                    using (GraphicsPath p2 = RoundRectPath(new RectangleF(r.X + 38, r.Y + 43, r.Width - 48, 28), 5f)) g.FillPath(b, p2);
                }
                using (SolidBrush b = new SolidBrush(line))
                {
                    g.FillRectangle(b, r.X + 45, r.Y + 19, 28, 4);
                    g.FillRectangle(b, r.X + 45, r.Y + 26, 40, 3);
                    g.FillRectangle(b, r.X + 45, r.Y + 51, 36, 4);
                }
                using (SolidBrush b = new SolidBrush(Color.FromArgb(40, 120, 245)))
                {
                    using (GraphicsPath bp = RoundRectPath(new RectangleF(r.X + 45, r.Y + 59, 26, 7), 3f)) g.FillPath(b, bp);
                }
                g.Restore(state);
            }
            StrokeRound(g, new RectangleF(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f), 8f, Border, 1f);
        }

        // ---------------- Footer / toast / tooltip ----------------
        private void PaintFooter(Graphics g, int w, int h)
        {
            int cx = SidebarW + 28;
            int cw = w - SidebarW - 56;
            float top = h - 34;
            using (Pen lp = new Pen(Divider, 1f))
                g.DrawLine(lp, cx, top, cx + cw, top);
            Color dot; string st; Color stCol;
            if (engineState == "online") { dot = Success; st = "远程协助服务运行正常"; stCol = TextSecondary; }
            else if (engineState == "starting") { dot = Warning; st = string.IsNullOrEmpty(engineDetail) ? "正在启动远程协助服务…" : engineDetail; stCol = Warning; }
            else if (engineState == "paused") { dot = TextMuted; st = "远程协助服务已暂停"; stCol = TextMuted; }
            else { dot = Danger; st = string.IsNullOrEmpty(engineDetail) ? "远程协助服务异常" : engineDetail; stCol = Danger; }
            using (SolidBrush db = new SolidBrush(Color.FromArgb(dark ? 46 : 36, dot)))
                g.FillEllipse(db, cx, top + 12, 12, 12);
            using (SolidBrush db2 = new SolidBrush(dot))
                g.FillEllipse(db2, cx + 3, top + 15, 6, 6);
            DrawStr(g, st, UiFont(8.0f, false), new RectangleF(cx + 16, top + 2, cw - 220, 30), stCol, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "CrossDesk v" + EngineHost.ClientVersion + " · 自托管 · 服务 " + host.ServerAddress, UiFont(7.7f, false), new RectangleF(cx + cw - 320, top + 2, 320, 30), TextMuted, StringAlignment.Far, StringAlignment.Center, true);
        }

        private void PaintToast(Graphics g, int w, int h)
        {
            if (toastUntil == 0) return;
            int remain = unchecked(toastUntil - Environment.TickCount);
            if (remain <= 0) { toastUntil = 0; return; }
            float alpha = remain < 320 ? remain / 320f : 1f;
            if (alpha < 0.05f) return;
            Font tf = UiFont(9.2f, false);
            float tw = TextW(g, toastText, tf);
            int cw = w - SidebarW - 56;
            float bw = Math.Min(tw + 62, cw - 40);
            RectangleF r = new RectangleF(SidebarW + 28 + (cw - bw) / 2f, h - 94, bw, 40);
            FillRound(g, new RectangleF(r.X, r.Y + 4, r.Width, r.Height), 12f, Color.FromArgb((int)(28 * alpha), 0, 0, 0));
            FillRound(g, r, 12f, Color.FromArgb((int)(242 * alpha), 23, 32, 51));
            RectangleF ic = new RectangleF(r.X + 11, r.Y + 10, 20, 20);
            Color iconCol = toastKind == 2 ? Color.FromArgb(255, 126, 126) : (toastKind == 1 ? Color.FromArgb(76, 222, 168) : Color.FromArgb(120, 178, 255));
            using (SolidBrush ib = new SolidBrush(Color.FromArgb((int)(48 * alpha), iconCol)))
                g.FillEllipse(ib, ic);
            string gl = toastKind == 2 ? "\uE711" : (toastKind == 1 ? "\uE73E" : "\uE946");
            Glyph(g, gl, IconFont(7.6f), ic, Color.FromArgb((int)(255 * alpha), iconCol), StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, toastText, tf, new RectangleF(r.X + 40, r.Y, r.Width - 50, r.Height), Color.FromArgb((int)(255 * alpha), 255, 255, 255), StringAlignment.Near, StringAlignment.Center, true);
        }

        private void PaintTooltip(Graphics g, int w, int h)
        {
            if (hoverKey.Length == 0 || tooltipShownFor != hoverKey || ctxMenuOpen) return;
            HitRegion hit = null;
            for (int i = 0; i < hits.Count; i++)
            {
                if (hits[i].Key == hoverKey) { hit = hits[i]; break; }
            }
            if (hit == null || string.IsNullOrEmpty(hit.Tip)) return;
            Font tf = UiFont(8.2f, false);
            float tw = TextW(g, hit.Tip, tf);
            float bw = tw + 20, bh = 28;
            float x = hit.Rect.X + hit.Rect.Width / 2f - bw / 2f;
            if (x < 8) x = 8;
            if (x + bw > w - 8) x = w - 8 - bw;
            float y = hit.Rect.Bottom + 8;
            if (y + bh > h - 8) y = hit.Rect.Y - bh - 8;
            if (y < 4) y = 4;
            RectangleF r = new RectangleF(x, y, bw, bh);
            FillRound(g, r, 7f, dark ? Color.FromArgb(238, 245, 255) : Color.FromArgb(20, 28, 45));
            DrawStr(g, hit.Tip, tf, new RectangleF(r.X + 10, r.Y, r.Width - 20, r.Height), dark ? Color.FromArgb(23, 32, 51) : Color.White, StringAlignment.Center, StringAlignment.Center, false);
        }

        // ---------------- Device right-click context menu ----------------
        private RectangleF DeviceContextMenuRect(int w, int h)
        {
            float mw = 216f, mh = 210f;
            float x = ctxMenuAt.X, y = ctxMenuAt.Y;
            if (x + mw > w - 8) x = w - mw - 8;
            if (y + mh > h - 8) y = h - mh - 8;
            if (x < 8) x = 8;
            if (y < 8) y = 8;
            return new RectangleF(x, y, mw, mh);
        }

        private void PaintDeviceContextMenu(Graphics g, int w, int h)
        {
            if (string.IsNullOrEmpty(ctxMenuId)) return;
            RectangleF menu = DeviceContextMenuRect(w, h);
            string dispName = DeviceDisplayName(ctxMenuId);
            bool fav = IsFavoriteId(ctxMenuId);
            FillRound(g, new RectangleF(menu.X, menu.Y + 6, menu.Width, menu.Height), 12f, Color.FromArgb(dark ? 90 : 30, 0, 0, 0));
            FillRound(g, new RectangleF(menu.X + 1, menu.Y + 3, menu.Width, menu.Height), 12f, Color.FromArgb(dark ? 50 : 18, 0, 0, 0));
            FillRound(g, menu, 12f, BgCard);
            StrokeRound(g, new RectangleF(menu.X + 0.5f, menu.Y + 0.5f, menu.Width - 1f, menu.Height - 1f), 12f, Border, 1f);
            // header: device name + id
            DrawStr(g, dispName, UiFont(9.3f, true), new RectangleF(menu.X + 14, menu.Y + 9, menu.Width - 28, 20), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "设备 ID  " + FormatId(ctxMenuId), UiFont(7.7f, false), new RectangleF(menu.X + 14, menu.Y + 28, menu.Width - 28, 16), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            using (Pen dp = new Pen(Divider, 1f)) g.DrawLine(dp, menu.X + 10, menu.Y + 49.5f, menu.Right - 10, menu.Y + 49.5f);

            float iy = menu.Y + 55f;
            float ih = 35f;
            RectangleF mRename = new RectangleF(menu.X + 6, iy, menu.Width - 12, ih);
            if (IsHover("ctx_rename")) FillRound(g, mRename, 8f, Hover);
            Glyph(g, "\uE70F", IconFont(9.4f), new RectangleF(mRename.X + 8, mRename.Y, 22, mRename.Height), TextSecondary, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "重命名", UiFont(8.9f, false), new RectangleF(mRename.X + 36, mRename.Y, mRename.Width - 42, mRename.Height), TextPrimary);
            AddHit(mRename, "ctx_rename", "重命名该设备", delegate { string rid = ctxMenuId; CloseContextMenu(); OpenRenameDialog(rid); });

            RectangleF mFav = new RectangleF(menu.X + 6, iy + ih, menu.Width - 12, ih);
            if (IsHover("ctx_fav")) FillRound(g, mFav, 8f, Hover);
            Glyph(g, fav ? "\uE735" : "\uE734", IconFont(9.4f), new RectangleF(mFav.X + 8, mFav.Y, 22, mFav.Height), fav ? Warning : TextSecondary, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, fav ? "移出常用设备" : "添加到常用设备", UiFont(8.9f, false), new RectangleF(mFav.X + 36, mFav.Y, mFav.Width - 42, mFav.Height), TextPrimary);
            AddHit(mFav, "ctx_fav", fav ? "移出常用设备" : "添加到常用设备", delegate { string fid = ctxMenuId; CloseContextMenu(); ToggleFavoriteForDevice(fid); });

            RectangleF mCopy = new RectangleF(menu.X + 6, iy + ih * 2, menu.Width - 12, ih);
            if (IsHover("ctx_copy")) FillRound(g, mCopy, 8f, Hover);
            Glyph(g, "\uE8C8", IconFont(9.4f), new RectangleF(mCopy.X + 8, mCopy.Y, 22, mCopy.Height), TextSecondary, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "复制设备 ID", UiFont(8.9f, false), new RectangleF(mCopy.X + 36, mCopy.Y, mCopy.Width - 42, mCopy.Height), TextPrimary);
            AddHit(mCopy, "ctx_copy", "复制该设备 ID", delegate { string cid = ctxMenuId; CloseContextMenu(); CopyToClipboard(cid); ShowToast("已复制设备 ID", 1); });

            using (Pen dp = new Pen(Divider, 1f)) g.DrawLine(dp, menu.X + 10, iy + ih * 3 + 5.5f, menu.Right - 10, iy + ih * 3 + 5.5f);

            RectangleF mDel = new RectangleF(menu.X + 6, iy + ih * 3 + 11, menu.Width - 12, 34);
            if (IsHover("ctx_delete")) FillRound(g, mDel, 8f, DangerSoft);
            Glyph(g, "\uE74D", IconFont(9.4f), new RectangleF(mDel.X + 8, mDel.Y, 22, mDel.Height), Danger, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "删除设备", UiFont(8.9f, false), new RectangleF(mDel.X + 36, mDel.Y, mDel.Width - 42, mDel.Height), Danger);
            AddHit(mDel, "ctx_delete", "从设备列表中删除该设备", delegate { string did = ctxMenuId; CloseContextMenu(); RemoveDeviceCompletely(did); });
        }

        // ---------------- Modal dialog ----------------
        private void DrawMultilineText(Graphics g, string text, Font font, RectangleF r, Color col, float lineH)
        {
            if (string.IsNullOrEmpty(text)) return;
            string[] lines = text.Replace("\r", "").Split('\n');
            float y = r.Y;
            for (int i = 0; i < lines.Length; i++)
            {
                if (y + lineH > r.Bottom + 2) break;
                if (lines[i].Length > 0)
                    DrawStr(g, lines[i], font, new RectangleF(r.X, y, r.Width, lineH), col, StringAlignment.Near, StringAlignment.Center, true);
                y += lineH;
            }
        }

        private void PaintDialog(Graphics g, int w, int h)
        {
            paintingDialog = true;
            using (SolidBrush scrim = new SolidBrush(Color.FromArgb(132, 7, 13, 26)))
                g.FillRectangle(scrim, 0, 0, w, h);
            RectangleF dr = DialogCardRect();
            FillRound(g, new RectangleF(dr.X - 2, dr.Y + 8, dr.Width + 4, dr.Height + 2), 18f, Color.FromArgb(55, 0, 0, 0));
            FillRound(g, dr, 14f, BgCard);
            StrokeRound(g, new RectangleF(dr.X + 0.5f, dr.Y + 0.5f, dr.Width - 1f, dr.Height - 1f), 14f, Border, 1f);

            if (dialogMode == 3)
            {
                PaintShortcutDialog(g, dr);
                paintingDialog = false;
                return;
            }
            if (dialogMode == 4)
            {
                PaintServerHelpDialog(g, dr);
                paintingDialog = false;
                return;
            }
            if (dialogMode == 5)
            {
                PaintWakeHelpDialog(g, dr);
                paintingDialog = false;
                return;
            }
            if (dialogMode == 7)
            {
                PaintAccountDialog(g, dr);
                paintingDialog = false;
                return;
            }

            bool renameMode = dialogMode == 2;
            bool pathMode = dialogMode == 6;
            string title = renameMode ? "重命名设备" : pathMode ? (proxyEditMode == "transfer" ? "编辑文件存储路径" : "编辑网络代理地址") : "修改本设备验证码";
            DrawStr(g, title, UiFont(13.2f, true), new RectangleF(dr.X + 30, dr.Y + 22, dr.Width - 60, 28), TextPrimary);
            string subtitle = renameMode ? ("设备 ID  " + FormatId(renameTargetId)) : pathMode
                ? (proxyEditMode == "transfer" ? "移动设备传输的文件将保存到该文件夹" : "支持 http://127.0.0.1:7890 或 socks5://127.0.0.1:1080")
                : "请输入 6 位字母或数字作为新的连接验证码";
            DrawStr(g, subtitle, UiFont(8.6f, false), new RectangleF(dr.X + 30, dr.Y + 52, dr.Width - 60, 22), TextSecondary);

            DrawInputFrame(g, renameMode ? renameBox : (pathMode ? pathBox : dialogCode));
            if (!renameMode && !pathMode && dialogBusy)
            {
                DrawSpinner(g, new PointF(dr.X + 38, dr.Y + 162), 13f, Accent, spinnerAngle);
                DrawStr(g, "正在保存新验证码…", UiFont(8.5f, false), new RectangleF(dr.X + 54, dr.Y + 150, 260, 22), Accent);
            }
            else if (!renameMode && !string.IsNullOrEmpty(dialogError))
            {
                DrawStr(g, dialogError, UiFont(8.5f, false), new RectangleF(dr.X + 30, dr.Y + 148, dr.Width - 60, 24), Danger);
            }
            else
            {
                string hint = renameMode ? (AccountLoggedIn() ? "名称会同步到同一账户的设备，留空则恢复默认名称" : "名称保存在本机，登录同一账户后自动同步；留空恢复默认")
                    : pathMode ? (proxyEditMode == "transfer" ? "点击保存后写入引擎配置，移动设备传输时使用此目录" : "修改代理地址后需重启引擎生效，代理模式请到网络页切换")
                    : "修改后立即生效，请把新验证码告知协助方";
                DrawStr(g, hint, UiFont(8.3f, false), new RectangleF(dr.X + 30, dr.Y + 150, dr.Width - 60, 22), TextMuted);
            }

            RectangleF saveR = new RectangleF(dr.Right - 30 - 112, dr.Bottom - 56, 112, 38);
            RectangleF cancelR = new RectangleF(saveR.X - 12 - 86, dr.Bottom - 56, 86, 38);
            Button(g, cancelR, "取消", 2, "dlg_cancel", !dialogBusy, "取消", delegate { CloseDialog(); });
            Button(g, saveR, (!renameMode && !pathMode && dialogBusy) ? "保存中…" : "保存", 0, "dlg_save", !dialogBusy,
                renameMode ? "保存设备名称" : pathMode ? "保存路径" : "保存新的验证码",
                delegate
                {
                    if (renameMode) SaveRenameDialog();
                    else if (pathMode) SavePathDialog();
                    else SavePasswordDialog();
                });
            paintingDialog = false;
        }

        private void PaintShortcutDialog(Graphics g, RectangleF dr)
        {
            ShortcutItem it = null;
            for (int i = 0; i < ShortcutCatalog.Items.Count; i++) if (ShortcutCatalog.Items[i].Id == shortcutEditId) { it = ShortcutCatalog.Items[i]; break; }
            DrawStr(g, "修改功能快捷键", UiFont(13.2f, true), new RectangleF(dr.X + 30, dr.Y + 20, dr.Width - 60, 28), TextPrimary);
            DrawStr(g, it != null ? it.Label : "", UiFont(9.0f, false), new RectangleF(dr.X + 30, dr.Y + 50, dr.Width - 60, 22), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);

            RectangleF box = new RectangleF(dr.X + 30, dr.Y + 82, dr.Width - 60, 74);
            FillRound(g, box, 10f, BgInput);
            StrokeRound(g, new RectangleF(box.X + 0.5f, box.Y + 0.5f, box.Width - 1f, box.Height - 1f), 10f, Border, 1f);
            string combo = shortcutCaptureCombo ?? "";
            if (combo.Length == 0)
            {
                DrawStr(g, "未设置，请按下新的组合键", UiFont(9.4f, false), box, TextMuted, StringAlignment.Center, StringAlignment.Center, false);
            }
            else
            {
                string[] parts = combo.Split('+');
                Font cf = UiFont(10.2f, true);
                float total = 0f;
                float[] widths = new float[parts.Length];
                for (int i = 0; i < parts.Length; i++)
                {
                    widths[i] = TextW(parts[i], cf) + 24f;
                    if (widths[i] < 42f) widths[i] = 42f;
                    total += widths[i] + (i > 0 ? 8f : 0f);
                }
                float x = box.X + (box.Width - total) / 2f;
                for (int i = 0; i < parts.Length; i++)
                {
                    RectangleF chip = new RectangleF(x, box.Y + 20, widths[i], 34);
                    FillRound(g, chip, 8f, dark ? Color.FromArgb(34, 78, 148) : Color.FromArgb(228, 239, 255));
                    StrokeRound(g, new RectangleF(chip.X + 0.5f, chip.Y + 0.5f, chip.Width - 1f, chip.Height - 1f), 8f,
                        dark ? Color.FromArgb(66, 116, 198) : Color.FromArgb(186, 212, 250), 1f);
                    DrawStr(g, parts[i], cf, chip, Accent, StringAlignment.Center, StringAlignment.Center, false);
                    x += widths[i] + 8f;
                }
            }
            DrawStr(g, "按下新的组合键（建议含 Ctrl/Alt/Shift），Backspace 清除，Esc 取消", UiFont(8.0f, false),
                new RectangleF(dr.X + 30, dr.Y + 166, dr.Width - 60, 22), TextMuted, StringAlignment.Near, StringAlignment.Center, true);
            if (!string.IsNullOrEmpty(shortcutCaptureError))
                DrawStr(g, shortcutCaptureError, UiFont(8.4f, false), new RectangleF(dr.X + 30, dr.Y + 190, dr.Width - 60, 22), Danger, StringAlignment.Near, StringAlignment.Center, true);

            RectangleF saveR = new RectangleF(dr.Right - 30 - 106, dr.Bottom - 54, 106, 36);
            RectangleF cancelR = new RectangleF(saveR.X - 10 - 78, dr.Bottom - 54, 78, 36);
            RectangleF clearR = new RectangleF(dr.X + 30, dr.Bottom - 54, 82, 36);
            Button(g, clearR, "清除", 2, "dlg_clear", true, "清除该快捷键", delegate { ClearShortcutDialog(); });
            Button(g, cancelR, "取消", 2, "dlg_cancel", true, "取消修改", delegate { CloseDialog(); });
            Button(g, saveR, "保存", 0, "dlg_save", true, "保存快捷键", delegate { SaveShortcutDialog(); });
        }

        private void PaintServerHelpDialog(Graphics g, RectangleF dr)
        {
            RectangleF ic = new RectangleF(dr.X + 30, dr.Y + 22, 34, 34);
            FillRound(g, ic, 9f, dark ? Color.FromArgb(44, 255, 190, 70) : Color.FromArgb(30, 235, 150, 20));
            Glyph(g, "\uE7BA", IconFont(11f), ic, Warning, StringAlignment.Center, StringAlignment.Center);
            DrawStr(g, "公网服务端配置 · 填写说明", UiFont(12.6f, true), new RectangleF(dr.X + 74, dr.Y + 24, dr.Width - 100, 28), TextPrimary);
            string body =
                "1. 信令服务器地址\n" +
                "   填写 主机:端口，例如 your-server.example.com:28080；可附加路径 /crossdesk。\n" +
                "   不要带 http://、https://、结尾斜杠或空格；官方公共节点填 public。\n\n" +
                "2. 客户端更新清单地址\n" +
                "   填 latest.json 的完整 URL，例如 http://your-server.example.com:28090/latest.json。\n" +
                "   服务端 CrossDeskUU.exe 与清单里的 sha256 必须一致，否则一键更新校验失败。\n\n" +
                "3. 服务端根证书\n" +
                "   默认留空，使用内置 root.cer；自建节点使用私有 CA 签发证书时，\n" +
                "   点击“选择证书…”导入该服务端的 .cer / .crt / .pem 文件。\n\n" +
                "4. TURN 中继模式\n" +
                "   默认“自动（推荐）”；纯局域网直连可选“仅 UDP”或“关闭 TURN”。\n\n" +
                "5. 保存与应用\n" +
                "   点击“保存并应用”后写入 settings.ini 并自动重启远程引擎；\n" +
                "   如果正在被远方控制，重启会导致连接短暂中断，请先结束远控再改。";
            DrawMultilineText(g, body, UiFont(8.5f, false), new RectangleF(dr.X + 30, dr.Y + 74, dr.Width - 60, dr.Height - 148), TextSecondary, 20f);
            RectangleF copyR = new RectangleF(dr.X + 30, dr.Bottom - 54, 108, 36);
            RectangleF okR = new RectangleF(dr.Right - 30 - 96, dr.Bottom - 54, 96, 36);
            Button(g, copyR, "复制示例", 1, "dlg_copy_help", true, "复制配置示例", delegate
            {
                CopyToClipboard("信令服务器：" + EngineHost.ServerArg + "\r\n更新地址：" + EngineHost.UpdateManifestUrl + "\r\nTURN 模式：auto");
                ShowToast("已复制配置示例", 1);
            });
            Button(g, okR, "知道了", 0, "dlg_cancel", true, "关闭填写说明", delegate { CloseDialog(); });
        }

        private void PaintWakeHelpDialog(Graphics g, RectangleF dr)
        {
            DrawStr(g, "远程开机协助", UiFont(12.8f, true), new RectangleF(dr.X + 30, dr.Y + 20, dr.Width - 60, 28), TextPrimary);
            DrawStr(g, "需要主板 BIOS 开启 Wake-on-LAN，并在路由器将外网 UDP 9 端口转发到本机 MAC/IP", UiFont(8.2f, false),
                new RectangleF(dr.X + 30, dr.Y + 50, dr.Width - 60, 22), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);
            DrawStr(g, "当前开关：" + (settings.WakeOnLan ? "已开启允许远程开机启动" : "未开启（可在常规设置中打开开关）"), UiFont(8.4f, true),
                new RectangleF(dr.X + 30, dr.Y + 76, dr.Width - 60, 20), settings.WakeOnLan ? Success : TextMuted);
            string info = BuildWakeInfo();
            RectangleF box = new RectangleF(dr.X + 30, dr.Y + 104, dr.Width - 60, dr.Height - 176);
            FillRound(g, box, 10f, BgInput);
            StrokeRound(g, new RectangleF(box.X + 0.5f, box.Y + 0.5f, box.Width - 1f, box.Height - 1f), 10f, Border, 1f);
            DrawMultilineText(g, info, NumFont(8.2f, false), new RectangleF(box.X + 14, box.Y + 10, box.Width - 28, box.Height - 20), TextSecondary, 18f);
            RectangleF copyR = new RectangleF(dr.X + 30, dr.Bottom - 54, 118, 36);
            RectangleF okR = new RectangleF(dr.Right - 30 - 96, dr.Bottom - 54, 96, 36);
            Button(g, copyR, "复制网卡信息", 1, "dlg_copy_wol", true, "复制本机网卡信息", delegate
            {
                CopyToClipboard(info);
                ShowToast("已复制本机网卡信息", 1);
            });
            Button(g, okR, "知道了", 0, "dlg_cancel", true, "关闭远程开机协助", delegate { CloseDialog(); });
        }

        private void PaintAccountDialog(Graphics g, RectangleF dr)
        {
            bool logged = AccountLoggedIn();
            string title = logged ? "账户中心" : (accountIsRegister ? "注册账户" : "登录账户");
            DrawStr(g, title, UiFont(13.2f, true), new RectangleF(dr.X + 30, dr.Y + 22, dr.Width - 60, 28), TextPrimary);
            string subtitle = logged
                ? "已登录：" + settings.AccountUser
                : "登录同一账户后，两台设备可免验证码直接远控";
            DrawStr(g, subtitle, UiFont(8.6f, false), new RectangleF(dr.X + 30, dr.Y + 52, dr.Width - 60, 22), TextSecondary, StringAlignment.Near, StringAlignment.Center, true);

            if (logged)
            {
                RectangleF card = new RectangleF(dr.X + 30, dr.Y + 92, dr.Width - 60, 168);
                FillRound(g, card, 12f, BgInput);
                StrokeRound(g, new RectangleF(card.X + 0.5f, card.Y + 0.5f, card.Width - 1f, card.Height - 1f), 12f, Border, 1f);
                RectangleF av = new RectangleF(card.X + 20, card.Y + 20, 44, 46);
                FillRound(g, av, 23f, Accent);
                Glyph(g, "\uE77B", IconFont(15f), av, Color.White, StringAlignment.Center, StringAlignment.Center);
                DrawStr(g, settings.AccountUser, UiFont(12.2f, true), new RectangleF(card.X + 78, card.Y + 18, card.Width - 98, 26), TextPrimary, StringAlignment.Near, StringAlignment.Center, true);
                using (SolidBrush dot = new SolidBrush(Success)) g.FillEllipse(dot, card.X + 79, card.Y + 55, 7, 7);
                DrawStr(g, "已登录 · 同账户免密已开启", UiFont(8.2f, false), new RectangleF(card.X + 92, card.Y + 46, card.Width - 112, 24), Success, StringAlignment.Near, StringAlignment.Center, true);
                using (Pen dv = new Pen(Divider, 1f)) g.DrawLine(dv, card.X + 20, card.Y + 84, card.Right - 20, card.Y + 84);

                DrawStr(g, "本机设备 ID", UiFont(7.8f, false), new RectangleF(card.X + 20, card.Y + 94, 120, 18), TextSecondary);
                string localDisp = localId.Length == 9 ? FormatId(localId) : "正在获取本机 ID…";
                DrawStr(g, localDisp, localId.Length == 9 ? NumFont(11.5f, true) : UiFont(9.0f, false), new RectangleF(card.X + 20, card.Y + 112, card.Width - 40, 24), localId.Length == 9 ? TextPrimary : TextMuted);
                bool reporting = localId.Length == 9 && localPwd.Length == 6 && allowAssist && engineState == "online";
                string bindLabel = reporting ? "在线凭据已上报 · 每 15 秒自动续期" : "等待本机协助上线后自动上报";
                DrawStr(g, bindLabel, UiFont(7.9f, false), new RectangleF(card.X + 20, card.Y + 138, card.Width - 40, 20), reporting ? Success : TextMuted, StringAlignment.Near, StringAlignment.Center, true);

                DrawMultilineText(g, "对方客户端也登录同一账户并开启本机协助后，\n在“我的设备”或“连接设备”页点击连接即可免验证码直连。",
                    UiFont(8.1f, false), new RectangleF(dr.X + 30, card.Bottom + 12, dr.Width - 60, 40), TextSecondary, 18f);

                if (dialogBusy)
                {
                    DrawSpinner(g, new PointF(dr.X + 37, dr.Y + 344), 12f, Accent, spinnerAngle);
                    DrawStr(g, "正在退出登录…", UiFont(8.3f, false), new RectangleF(dr.X + 52, dr.Y + 330, 240, 26), Accent);
                }
                else if (!string.IsNullOrEmpty(accountError))
                {
                    DrawStr(g, accountError, UiFont(8.2f, false), new RectangleF(dr.X + 30, dr.Y + 330, dr.Width - 60, 24), Danger, StringAlignment.Near, StringAlignment.Center, true);
                }

                RectangleF logoutR = new RectangleF(dr.X + 30, dr.Bottom - 54, 108, 36);
                RectangleF closeR = new RectangleF(dr.Right - 30 - 96, dr.Bottom - 54, 96, 36);
                Button(g, logoutR, dialogBusy ? "退出中…" : "退出登录", 3, "acct_logout", !dialogBusy, "退出当前账户并关闭同账户免密", delegate { AccountLogout(); });
                Button(g, closeR, "关闭", 0, "dlg_cancel", !dialogBusy, "关闭账户中心", delegate { CloseDialog(); });
                return;
            }

            RectangleF tabLogin = new RectangleF(dr.X + 30, dr.Y + 84, 96, 34);
            RectangleF tabReg = new RectangleF(tabLogin.Right + 8, dr.Y + 84, 96, 34);
            Button(g, tabLogin, "登录", accountIsRegister ? 2 : 1, "acct_tab_login", !dialogBusy, "登录已有账户", delegate { AccountSetMode(false); });
            Button(g, tabReg, "注册", accountIsRegister ? 1 : 2, "acct_tab_reg", !dialogBusy, "注册新账户", delegate { AccountSetMode(true); });

            DrawStr(g, "用户名", UiFont(8.4f, true), new RectangleF(dr.X + 32, dr.Y + 127, 200, 18), TextSecondary);
            DrawStr(g, "密码", UiFont(8.4f, true), new RectangleF(dr.X + 32, dr.Y + 199, 200, 18), TextSecondary);
            DrawInputFrame(g, accountUser);
            DrawInputFrame(g, accountPass);

            string hint = accountIsRegister
                ? "注册后自动登录；用户名 3-24 位，密码至少 6 位"
                : "还没有账户？点上方“注册”，账户仅用于同账户免密远控";
            DrawStr(g, hint, UiFont(8.0f, false), new RectangleF(dr.X + 30, dr.Y + 269, dr.Width - 60, 20), TextMuted, StringAlignment.Near, StringAlignment.Center, true);

            if (dialogBusy)
            {
                DrawSpinner(g, new PointF(dr.X + 37, dr.Y + 307), 12f, Accent, spinnerAngle);
                DrawStr(g, accountIsRegister ? "正在注册并登录…" : "正在登录账户…", UiFont(8.3f, false), new RectangleF(dr.X + 52, dr.Y + 294, 240, 26), Accent);
            }
            else if (!string.IsNullOrEmpty(accountError))
            {
                DrawMultilineText(g, accountError, UiFont(8.1f, false), new RectangleF(dr.X + 30, dr.Y + 294, dr.Width - 60, 40), Danger, 17f);
            }

            RectangleF cancelR = new RectangleF(dr.Right - 30 - 86, dr.Bottom - 54, 86, 36);
            RectangleF submitR = new RectangleF(cancelR.X - 12 - 112, dr.Bottom - 54, 112, 36);
            Button(g, cancelR, "取消", 2, "dlg_cancel", !dialogBusy, "取消", delegate { CloseDialog(); });
            string submitLabel = dialogBusy ? (accountIsRegister ? "注册中…" : "登录中…") : (accountIsRegister ? "注册并登录" : "登录");
            Button(g, submitR, submitLabel, 0, "acct_submit", !dialogBusy, accountIsRegister ? "注册并登录账户" : "登录账户", delegate { AccountSubmit(); });
        }
    }
}