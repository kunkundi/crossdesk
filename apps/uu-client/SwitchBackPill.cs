using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace CrossDeskUU
{
    internal sealed class SwitchBackPill : Form
    {
        private readonly Action onClick;
        private readonly Timer followTimer;
        private bool hover;
        private bool temporarilyHidden;

        [StructLayout(LayoutKind.Sequential)]
        private struct RECT { public int Left; public int Top; public int Right; public int Bottom; }

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
        [DllImport("user32.dll")]
        private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern bool IsIconic(IntPtr hWnd);

        public SwitchBackPill(Action onClick)
        {
            this.onClick = onClick;
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            ClientSize = new Size(81, 33);
            TopMost = true;
            ShowInTaskbar = false;
            DoubleBuffered = true;
            BackColor = Color.FromArgb(247, 249, 252);
            Cursor = Cursors.Hand;
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            followTimer = new Timer();
            followTimer.Interval = 180;
            followTimer.Tick += delegate { FollowEngineWindow(); };
        }

        protected override bool ShowWithoutActivation
        {
            get { return true; }
        }

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= 0x08000000; // WS_EX_NOACTIVATE
                return cp;
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            UpdateRegion();
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            UpdateRegion();
        }

        private void UpdateRegion()
        {
            using (GraphicsPath p = Round(new RectangleF(0, 0, Width, Height), 8))
            {
                Region old = Region;
                Region = new Region(p);
                if (old != null) old.Dispose();
            }
        }

        public void ShowPill()
        {
            temporarilyHidden = false;
            followTimer.Start();
            FollowEngineWindow();
            if (!temporarilyHidden)
            {
                Show();
                BringToFront();
            }
            Invalidate();
        }

        public void HidePill()
        {
            followTimer.Stop();
            Hide();
        }

        private void FollowEngineWindow()
        {
            IntPtr engine = FindWindow(null, "CrossDesk");
            RECT r = new RECT();
            bool ok = engine != IntPtr.Zero && IsWindowVisible(engine) && !IsIconic(engine) && GetWindowRect(engine, out r);
            if (!ok)
            {
                if (Visible) Hide();
                temporarilyHidden = true;
                return;
            }
            // The official CrossDesk window's "桌面墙" capsule is at (216, 46, 81, 33)
            // relative to the outer window rect. Place this button right next to it
            // with the same size and top alignment.
            int x = r.Left + 305;
            int y = r.Top + 46;
            if (Location.X != x || Location.Y != y) Location = new Point(x, y);
            if (!Visible)
            {
                temporarilyHidden = false;
                Show();
            }
            BringToFront();
        }

        private static GraphicsPath Round(RectangleF r, float rad)
        {
            float d = rad * 2f;
            GraphicsPath p = new GraphicsPath();
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.Clear(Parent != null ? Parent.BackColor : Color.White);
            Color bg = hover ? Color.FromArgb(234, 243, 255) : Color.FromArgb(247, 249, 252);
            Color bd = hover ? Color.FromArgb(47, 123, 246) : Color.FromArgb(213, 222, 235);
            Color fg = hover ? Color.FromArgb(31, 95, 224) : Color.FromArgb(51, 65, 85);
            using (GraphicsPath p = Round(new RectangleF(0.5f, 0.5f, Width - 1f, Height - 1f), 8))
            using (SolidBrush b = new SolidBrush(bg))
            using (Pen pen = new Pen(bd, 1f))
            {
                g.FillPath(b, p);
                g.DrawPath(pen, p);
            }
            using (Font f = new Font("Microsoft YaHei UI", 8.4f, FontStyle.Regular))
            using (SolidBrush tb = new SolidBrush(fg))
            {
                StringFormat sf = new StringFormat();
                sf.Alignment = StringAlignment.Center;
                sf.LineAlignment = StringAlignment.Center;
                g.DrawString("切回 UU", f, tb, new RectangleF(0, 0, Width, Height), sf);
            }
        }

        protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hover = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            if (e.Button == MouseButtons.Left && onClick != null) onClick();
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing && followTimer != null) followTimer.Dispose();
            base.Dispose(disposing);
        }
    }
}