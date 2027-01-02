using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Security;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

namespace CrossDeskUU
{
    internal sealed class HitRegion
    {
        public string Key;
        public RectangleF Rect;
        public string Tip;
        public Action Click;
    }

    internal sealed class InputBox
    {
        public string Key;
        public string Placeholder;
        public TextBox Box;
        public Label Hint;
        public Rectangle Rect;
    }

    internal sealed class SidebarDevice
    {
        public string Id;
        public string Name;
        public bool Favorite;
        public string Time;
        public bool Online = true;
        public bool AccountSynced = false;
    }

    internal sealed class PreviewThumbCache
    {
        public string Path = "";
        public DateTime Stamp = DateTime.MinValue;
        public Image Image = null;
        public int ScanAt = 0;
        public bool Scanned = false;
    }

    internal sealed partial class MainForm : Form
    {
        private const int SidebarW = 228;
        private const int TopH = 56;
        private const int WM_NCLBUTTONDOWN = 0xA1;
        private const int HTCAPTION = 0x2;

        [DllImport("user32.dll")]
        private static extern bool ReleaseCapture();
        [DllImport("user32.dll")]
        private static extern IntPtr SendMessage(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam);
        [DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr hWnd);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern bool SetWindowText(IntPtr hWnd, string lpString);

        private AppSettings settings;
        private EngineHost host;

        // appearance / navigation
        private bool dark;
        private int page; // 0 device detail, 1 connect, 2 all devices, 3 local assist, 4 settings
        private string hoverKey = "";
        private string pressedKey = "";
        private DateTime hoverSince = DateTime.MinValue;
        private string tooltipShownFor = "";

        // engine state
        private string engineState = "starting";
        private string engineDetail = "正在启动远程引擎…";
        private string localId = "";
        private string localPwd = "";
        private bool allowAssist = true;
        private bool refreshingPwd = false;
        private bool connecting = false;

        // modal + toast
        private int dialogMode; // 0 none, 1 edit password, 2 rename device
        private string renameTargetId = "";
        private string dialogError = "";
        private bool dialogBusy = false;
        private string toastText = "";
        private int toastKind = 0; // 0 info, 1 success, 2 error
        private int toastUntil = 0;

        // inputs
        private InputBox peerId;
        private InputBox peerCode;
        private InputBox favId;
        private InputBox favNote;
        private InputBox dialogCode;
        private InputBox renameBox;
        private InputBox serverHostInput;
        private InputBox serverUpdateInput;
        private InputBox serverCertInput;
        private InputBox pathBox;
        private InputBox accountUser;
        private InputBox accountPass;
        private string focusedKey = "";
        private bool filtering = false;

        // account / same-account passwordless remote
        private bool accountLookupBusy = false;
        private bool accountSyncBusy = false;
        private bool accountIsRegister = false;
        private string accountError = "";
        private DateTime nextAccountHeartbeat = DateTime.MinValue;
        private DateTime lastAccountSyncAt = DateTime.MinValue;
        private bool accountTlsInstalled = false;
        private bool accountListBusy = false;
        private DateTime nextAccountListRefresh = DateTime.MinValue;

        // remote session window title sync (uses My Devices naming)
        private readonly Dictionary<IntPtr, string> remoteWindowPeers = new Dictionary<IntPtr, string>();
        private List<IntPtr> pendingRemoteExistingWindows = new List<IntPtr>();
        private string pendingRemotePeer = "";
        private int pendingRemoteWindowSince = 0;
        private int pendingRemoteWindowUntil = 0;
        private int lastRemoteTitleSyncTick = 0;

        // hit testing
        private readonly List<HitRegion> hits = new List<HitRegion>();

        // resources
        private readonly Dictionary<string, Font> fonts = new Dictionary<string, Font>();
        private string uiFamily = "Microsoft YaHei UI";
        private string numFamily = "Segoe UI";
        private System.Windows.Forms.Timer uiTimer;
        private NotifyIcon trayIcon;
        private bool exiting = false;
        private bool trayTipShown = false;
        private bool defaultUiMode = false;
        private SwitchBackPill switchPill;
        private string updateState = "idle"; // idle, checking, downloading, latest, applying, error
        private string updateMessage = "";
        private bool updateSilent = false;
        private string selectedRecentId = "";
        private bool recentMenuOpen = false;
        private bool ctxMenuOpen = false;
        private string ctxMenuId = "";
        private Point ctxMenuAt;
        private bool devicesCollapsed = false;
        private int allDevicesScroll = 0;
        private float spinnerAngle = 0f;

        // settings page
        private int settingsTab = 0; // 0 general, 1 security, 2 keyboard, 3 network, 4 public server
        private int settingsScroll = 0;
        private int settingsMaxScroll = 0;
        private bool settingsClipping = false;
        private RectangleF settingsClipRect = RectangleF.Empty;
        private int serverLatencyMs = -1;
        private bool testingServer = false;
        private string proxyEditMode = "transfer";
        private DateTime nextAutoUpdateCheck = DateTime.MaxValue;

        // shortcut capture dialog
        private string shortcutEditId = "";
        private string shortcutCaptureCombo = "";
        private string shortcutCaptureError = "";

        // global hotkeys
        private readonly Dictionary<uint, string> hotkeyMap = new Dictionary<uint, string>();
        private IntPtr keyboardHook = IntPtr.Zero;
        private LowLevelKeyboardProc keyboardHookProc;
        private delegate IntPtr LowLevelKeyboardProc(int nCode, IntPtr wParam, IntPtr lParam);
        [StructLayout(LayoutKind.Sequential)]
        private struct KBDLLHOOKSTRUCT { public uint vkCode; public uint scanCode; public uint flags; public uint time; public IntPtr dwExtraInfo; }
        [DllImport("user32.dll")]
        private static extern IntPtr SetWindowsHookEx(int idHook, LowLevelKeyboardProc lpfn, IntPtr hMod, uint dwThreadId);
        [DllImport("user32.dll")]
        private static extern bool UnhookWindowsHookEx(IntPtr hhk);
        [DllImport("user32.dll")]
        private static extern IntPtr CallNextHookEx(IntPtr hhk, int nCode, IntPtr wParam, IntPtr lParam);
        [DllImport("user32.dll")]
        private static extern short GetAsyncKeyState(int nVirtKey);
        [DllImport("user32.dll")]
        private static extern short GetKeyState(int nVirtKey);
        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr GetModuleHandle(string lpModuleName);

        // native helpers for real settings behavior
        [DllImport("user32.dll")]
        private static extern uint SetThreadExecutionState(uint esFlags);
        [DllImport("user32.dll")]
        private static extern bool RegisterHotKey(IntPtr hWnd, int id, uint fsModifiers, uint vk);
        [DllImport("user32.dll")]
        private static extern bool UnregisterHotKey(IntPtr hWnd, int id);
        [DllImport("user32.dll")]
        private static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);
        [DllImport("user32.dll")]
        private static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);
        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern bool PostMessage(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);
        [DllImport("user32.dll")]
        private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);
        [DllImport("user32.dll")]
        private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
        [DllImport("user32.dll")]
        private static extern bool IsZoomed(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern IntPtr GetForegroundWindow();
        private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
        [StructLayout(LayoutKind.Sequential)]
        private struct RECT { public int Left, Top, Right, Bottom; }

        // remote desktop preview thumbnail cache (engine-generated screenshots, per device)
        private readonly Dictionary<string, PreviewThumbCache> thumbCache = new Dictionary<string, PreviewThumbCache>();

        [DllImport("user32.dll")]
        private static extern bool SetProcessDPIAware();
        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

        public MainForm()
        {
            settings = AppSettings.Load();
            dark = settings.Dark;
            allowAssist = settings.AutoAssist;

            uiFamily = FontExists("Microsoft YaHei UI") ? "Microsoft YaHei UI" : (FontExists("Microsoft YaHei") ? "Microsoft YaHei" : "Arial");
            numFamily = FontExists("Segoe UI") ? "Segoe UI" : "Arial";

            Text = "CrossDesk 远程";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(1280, 820);
            MinimumSize = new Size(1024, 680);
            DoubleBuffered = true;
            BackColor = BgMain;
            ShowInTaskbar = true;
            KeyPreview = true;
            AutoScaleMode = AutoScaleMode.None;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            CreateInputs();
            SetupTray();
            engineState = allowAssist ? "starting" : "paused";
            engineDetail = allowAssist ? "正在启动远程引擎…" : "已暂停远程协助";

            host = new EngineHost(settings,
                delegate(string st, string detail)
                {
                    PostToUi(delegate
                    {
                        engineState = st;
                        engineDetail = detail;
                        if (st == "paused") { localPwd = ""; refreshingPwd = false; }
                        Invalidate();
                    });
                },
                delegate(string id, string pwd)
                {
                    PostToUi(delegate
                    {
                        if (id != null && id.Length == 9) localId = id;
                        if (pwd != null) localPwd = pwd;
                        if (localId.Length == 9 && localPwd.Length == 6) ScheduleAccountSync(true);
                        Invalidate();
                    });
                });

            uiTimer = new System.Windows.Forms.Timer();
            uiTimer.Interval = 100;
            uiTimer.Tick += OnUiTick;
            uiTimer.Start();
            UpdateWindowRegion();
        }

        private static bool FontExists(string name)
        {
            using (InstalledFontCollection col = new InstalledFontCollection())
            {
                foreach (FontFamily f in col.Families)
                {
                    if (string.Equals(f.Name, name, StringComparison.OrdinalIgnoreCase)) return true;
                }
            }
            return false;
        }

        private static string FormatId(string id)
        {
            if (id != null && id.Length == 9)
                return id.Substring(0, 3) + " " + id.Substring(3, 3) + " " + id.Substring(6, 3);
            return id ?? "";
        }

        private void PostToUi(Action action)
        {
            try
            {
                if (IsDisposed) return;
                if (IsHandleCreated && InvokeRequired) BeginInvoke((MethodInvoker)delegate { try { action(); } catch { } });
                else action();
            }
            catch { }
        }

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ClassStyle |= 0x20000;
                return cp;
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            try
            {
                int pref = 2;
                // DWMWA_WINDOW_CORNER_PREFERENCE = 33 (Windows 11)
                DwmSetWindowAttribute(Handle, 33, ref pref, sizeof(int));
            }
            catch { }
        }

        [DllImport("dwmapi.dll")]
        private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            host.Start();
            SyncAutoStartRegistry();
            ApplyKeepAwake();
            RegisterAllHotKeys();
            if (settings.AutoUpdate) nextAutoUpdateCheck = DateTime.Now.AddSeconds(35);
            LayoutInputs();
            Invalidate();
        }

        private void OnUiTick(object sender, EventArgs e)
        {
            host.KeepHidden();
            bool needPaint = false;
            if (engineState == "starting" || connecting || (dialogMode == 7 && dialogBusy))
            {
                spinnerAngle = (spinnerAngle + 24f) % 360f;
                needPaint = true;
            }
            int now = Environment.TickCount;
            if (toastUntil != 0 && unchecked(now - toastUntil) > 0)
            {
                toastUntil = 0;
                needPaint = true;
            }
            if (hoverKey.Length > 0 && tooltipShownFor != hoverKey && (DateTime.Now - hoverSince).TotalMilliseconds > 380)
            {
                tooltipShownFor = hoverKey;
                needPaint = true;
            }
            if (settings.AutoUpdate && DateTime.Now >= nextAutoUpdateCheck && updateState == "idle" && !connecting && dialogMode == 0)
            {
                nextAutoUpdateCheck = DateTime.Now.AddMinutes(30);
                StartOneClickUpdateInternal(true);
            }
            if (AccountLoggedIn() && allowAssist && engineState == "online" && localId.Length == 9 && localPwd.Length == 6
                && DateTime.Now >= nextAccountHeartbeat)
            {
                nextAccountHeartbeat = DateTime.Now.AddSeconds(15);
                ScheduleAccountSync(true);
            }
            if (AccountLoggedIn() && DateTime.Now >= nextAccountListRefresh && !accountListBusy)
            {
                nextAccountListRefresh = DateTime.Now.AddSeconds(10);
                RefreshAccountDevicesAsync();
            }
            SyncRemoteWindowTitles();
            if (needPaint) Invalidate();
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            UpdateWindowRegion();
            LayoutInputs();
            Invalidate();
        }

        private void UpdateWindowRegion()
        {
            try
            {
                // Windows 11 原生支持抗锯齿圆角（DWM），无需设置 1bit 裁剪 Region；
                // Windows 10 只能使用 Region，收窄到 8px 并配合内描边减轻台阶感。
                if (WindowState == FormWindowState.Maximized || WindowState == FormWindowState.Minimized || Environment.OSVersion.Version.Build >= 22000)
                {
                    Region = null;
                    return;
                }
                using (GraphicsPath path = RoundRectPath(new RectangleF(0, 0, Width, Height), 8))
                {
                    Region old = Region;
                    Region = new Region(path);
                    if (old != null) old.Dispose();
                }
            }
            catch { }
        }

        // ---------------- Inputs ----------------

        private InputBox CreateInput(string key, string placeholder, int maxLength, bool digitsOnly)
        {
            InputBox ib = new InputBox();
            ib.Key = key;
            ib.Placeholder = placeholder;
            TextBox tb = new TextBox();
            tb.BorderStyle = BorderStyle.None;
            tb.Font = UiFont(10.8f, false);
            tb.MaxLength = maxLength;
            tb.ShortcutsEnabled = true;
            tb.HideSelection = false;
            tb.AutoSize = false;
            tb.Height = 26;
            tb.Visible = false;
            Controls.Add(tb);
            Label hint = new Label();
            hint.AutoSize = false;
            hint.TextAlign = ContentAlignment.MiddleLeft;
            hint.Font = UiFont(10f, false);
            hint.Text = placeholder;
            hint.BackColor = Color.White;
            hint.Visible = false;
            hint.Cursor = Cursors.IBeam;
            hint.Click += delegate { try { tb.Focus(); } catch { } };
            Controls.Add(hint);
            ib.Box = tb;
            ib.Hint = hint;

            tb.TextChanged += delegate
            {
                if (filtering) return;
                FilterInput(ib);
                UpdateHint(ib);
                Invalidate();
            };
            tb.GotFocus += delegate
            {
                focusedKey = ib.Key;
                if (ib == peerId && ib.Box.Text.Length == 0) TryClipboardAutoFill();
                UpdateHint(ib);
                Invalidate();
            };
            tb.LostFocus += delegate
            {
                if (focusedKey == ib.Key) focusedKey = "";
                UpdateHint(ib);
                Invalidate();
            };
            tb.KeyDown += delegate(object s, KeyEventArgs ke)
            {
                if (ke.KeyCode == Keys.Enter)
                {
                    ke.SuppressKeyPress = true;
                    if (dialogMode == 2) SaveRenameDialog();
                    else if (dialogMode == 6) SavePathDialog();
                    else if (dialogMode == 7 && ib == accountUser) { try { accountPass.Box.Focus(); } catch { } }
                    else if (dialogMode == 7 && ib == accountPass) AccountSubmit();
                    else if (ib == dialogCode) SavePasswordDialog();
                    else if (ib == favNote || ib == favId) AddFavorite();
                    else if (ib == peerId || ib == peerCode) StartConnect();
                    else if (ib == serverHostInput || ib == serverUpdateInput || ib == serverCertInput) SavePublicServerConfig();
                }
                else if (ke.KeyCode == Keys.Escape)
                {
                    if (dialogMode != 0) CloseDialog();
                    else if (ctxMenuOpen) CloseContextMenu();
                }
            };
            return ib;
        }

        private void CreateInputs()
        {
            peerId = CreateInput("peerId", "请输入 9 位设备 ID", 18, true);
            peerCode = CreateInput("peerCode", "请输入 6 位验证码", 8, false);
            favId = CreateInput("favId", "设备 ID（9 位数字）", 12, true);
            favNote = CreateInput("favNote", "备注（可选）", 24, false);
            dialogCode = CreateInput("dialogCode", "输入新的 6 位验证码", 10, false);
            renameBox = CreateInput("renameBox", "输入设备名称（最多 12 个字）", 12, false);
            serverHostInput = CreateInput("serverHost", "例如 your-server.example.com:28080 或 public", 90, false);
            serverUpdateInput = CreateInput("serverUpdate", "http://服务器:端口/latest.json", 220, false);
            serverCertInput = CreateInput("serverCert", "留空使用内置证书 root.cer", 260, false);
            pathBox = CreateInput("pathBox", "输入完整路径", 260, false);
            accountUser = CreateInput("accountUser", "3-24 位字母、数字、下划线", 24, false);
            accountPass = CreateInput("accountPass", "至少 6 位密码", 72, false);
            try { accountPass.Box.UseSystemPasswordChar = true; } catch { }
        }

        private void FilterInput(InputBox ib)
        {
            string raw = ib.Box.Text ?? "";
            string filtered = raw;
            if (ib == peerId || ib == favId)
            {
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < raw.Length && sb.Length < 9; i++)
                {
                    if (raw[i] >= '0' && raw[i] <= '9') sb.Append(raw[i]);
                }
                filtered = sb.ToString();
            }
            else if (ib == peerCode || ib == dialogCode)
            {
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < raw.Length && sb.Length < 6; i++)
                {
                    char c = char.ToUpperInvariant(raw[i]);
                    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) sb.Append(c);
                }
                filtered = sb.ToString();
            }
            else if (ib == favNote)
            {
                if (raw.Length > 20) filtered = raw.Substring(0, 20);
            }
            else if (ib == renameBox)
            {
                if (raw.Length > 12) filtered = raw.Substring(0, 12);
            }
            else if (ib == accountUser)
            {
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < raw.Length && sb.Length < 24; i++)
                {
                    char c = raw[i];
                    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-') sb.Append(c);
                }
                filtered = sb.ToString();
            }
            else if (ib == accountPass)
            {
                filtered = raw.Replace("\r", "").Replace("\n", "");
                if (filtered.Length > 72) filtered = filtered.Substring(0, 72);
            }
            if (filtered != raw)
            {
                filtering = true;
                int pos = ib.Box.SelectionStart;
                ib.Box.Text = filtered;
                ib.Box.SelectionStart = Math.Min(pos, filtered.Length);
                filtering = false;
            }
        }

        private void SetFiltering(bool b) { filtering = b; }

        private void UpdateHint(InputBox ib)
        {
            bool show = ib.Box.Visible && ib.Box.Text.Length == 0;
            ib.Hint.Visible = show;
            if (show)
            {
                ib.Hint.ForeColor = TextMuted;
                ib.Hint.BackColor = BgInput;
                ib.Hint.BringToFront();
            }
        }

        private void StyleInputs()
        {
            InputBox[] arr = new InputBox[] { peerId, peerCode, favId, favNote, dialogCode, renameBox, serverHostInput, serverUpdateInput, serverCertInput, pathBox, accountUser, accountPass };
            for (int i = 0; i < arr.Length; i++)
            {
                InputBox ib = arr[i];
                ib.Box.BackColor = BgInput;
                ib.Box.ForeColor = TextPrimary;
                ib.Hint.ForeColor = TextMuted;
                ib.Hint.BackColor = BgInput;
            }
        }

        private Rectangle ServerHostFieldRect()
        {
            int cx = SidebarW + 28, cw = ClientSize.Width - SidebarW - 56;
            int top = 178 - settingsScroll;
            return new Rectangle(cx + 24, top + 86, cw - 48, 42);
        }
        private Rectangle ServerUpdateFieldRect()
        {
            int cx = SidebarW + 28, cw = ClientSize.Width - SidebarW - 56;
            int top = 178 - settingsScroll;
            return new Rectangle(cx + 24, top + 158, cw - 48, 42);
        }
        private Rectangle ServerCertFieldRect()
        {
            int cx = SidebarW + 28, cw = ClientSize.Width - SidebarW - 56;
            int top = 178 - settingsScroll;
            return new Rectangle(cx + 24, top + 348, cw - 48 - 100, 42);
        }

        private void LayoutInputs()
        {
            if (peerId == null) return;
            int w = ClientSize.Width;
            int h = ClientSize.Height;
            bool modal = dialogMode != 0;

            // connect page
            Rectangle card, idR, codeR, btnR;
            ConnectLayout(w, out card, out idR, out codeR, out btnR);
            PlaceInput(peerId, idR, page == 1 && !modal);
            PlaceInput(peerCode, codeR, page == 1 && !modal);

            // all devices page
            Rectangle addCard, listCard, fidR, fnoteR, favBtnR;
            AllDevicesLayout(w, h, out addCard, out listCard, out fidR, out fnoteR, out favBtnR);
            PlaceInput(favId, fidR, page == 2 && !modal);
            PlaceInput(favNote, fnoteR, page == 2 && !modal);

            // public server settings inputs (only visible when fully inside the scroll viewport)
            bool onServer = page == 4 && settingsTab == 4 && !modal;
            int viewTop = 178;
            int viewBottom = h - 46;
            PlaceServerInput(serverHostInput, ServerHostFieldRect(), onServer, viewTop, viewBottom);
            PlaceServerInput(serverUpdateInput, ServerUpdateFieldRect(), onServer, viewTop, viewBottom);
            PlaceServerInput(serverCertInput, ServerCertFieldRect(), onServer, viewTop, viewBottom);

            // dialog
            Rectangle dr = DialogCardRect();
            Rectangle dInput = new Rectangle(dr.X + 30, dr.Y + 98, dr.Width - 60, 44);
            PlaceInput(dialogCode, dInput, dialogMode == 1);
            PlaceInput(renameBox, dInput, dialogMode == 2);
            PlaceInput(pathBox, dInput, dialogMode == 6);
            bool acctFieldVisible = dialogMode == 7 && !AccountLoggedIn();
            PlaceInput(accountUser, new Rectangle(dr.X + 30, dr.Y + 148, dr.Width - 60, 42), acctFieldVisible);
            PlaceInput(accountPass, new Rectangle(dr.X + 30, dr.Y + 220, dr.Width - 60, 42), acctFieldVisible);

            StyleInputs();
            InputBox[] all = new InputBox[] { peerId, peerCode, favId, favNote, dialogCode, renameBox, serverHostInput, serverUpdateInput, serverCertInput, pathBox, accountUser, accountPass };
            for (int i = 0; i < all.Length; i++) UpdateHint(all[i]);
        }

        private void PlaceServerInput(InputBox ib, Rectangle r, bool onServer, int viewTop, int viewBottom)
        {
            bool visible = onServer && r.Y >= viewTop && r.Bottom <= viewBottom;
            PlaceInput(ib, r, visible);
        }

        private void PlaceInput(InputBox ib, Rectangle r, bool visible)
        {
            ib.Rect = r;
            ib.Box.Visible = visible;
            ib.Box.Bounds = new Rectangle(r.X + 14, r.Y + (r.Height - 26) / 2, r.Width - 28, 26);
            ib.Hint.Bounds = new Rectangle(r.X + 15, r.Y, r.Width - 30, r.Height);
            ib.Hint.Visible = visible && ib.Box.Text.Length == 0;
            if (ib.Hint.Visible) ib.Hint.BringToFront();
        }

        private Rectangle DialogCardRect()
        {
            int dw = 420, dh = 254;
            if (dialogMode == 3) dh = 286;
            else if (dialogMode == 4) { dw = 560; dh = 520; }
            else if (dialogMode == 5) { dw = 520; dh = 400; }
            else if (dialogMode == 7) { dw = 440; dh = 420; }
            return new Rectangle((ClientSize.Width - dw) / 2, (ClientSize.Height - dh) / 2, dw, dh);
        }

        private static bool ParseClipboardInfo(string clip, out string id, out string code)
        {
            id = "";
            code = "";
            if (string.IsNullOrEmpty(clip)) return false;
            Match mid = Regex.Match(clip, "(?:被协助\\s*ID|设备\\s*ID|设备ID|\\(?ID\\)?)\\s*[：:]\\s*([0-9][0-9 ]{7,14}[0-9])", RegexOptions.IgnoreCase);
            if (mid.Success) id = Regex.Replace(mid.Groups[1].Value, "[^0-9]", "");
            if (id.Length != 9)
            {
                id = "";
                Match m9 = Regex.Match(clip, "(?<![0-9])[0-9]{9}(?![0-9])");
                if (m9.Success) id = m9.Value;
            }
            if (id.Length != 9) id = "";
            Match mcode = Regex.Match(clip, "(?:连接密码|验证码|密码)\\s*[：:]\\s*([A-Za-z0-9]{6})(?![A-Za-z0-9])");
            if (mcode.Success) code = mcode.Groups[1].Value.ToUpperInvariant();
            if (code.Length != 6)
            {
                code = "";
                Match mc2 = Regex.Match(clip, "(?<![A-Za-z0-9])([A-Za-z0-9]{6})(?![A-Za-z0-9])");
                if (mc2.Success) code = mc2.Value.ToUpperInvariant();
            }
            if (code.Length != 6) code = "";
            return id.Length == 9 || code.Length == 6;
        }

        private void TryClipboardAutoFill()
        {
            if (!settings.ClipboardDetect) return;
            string clip = GetClipboardText();
            string cid, ccode;
            if (!ParseClipboardInfo(clip, out cid, out ccode)) return;
            bool filled = false;
            string what = "";
            if (cid.Length == 9 && cid != localId && peerId.Box.Text.Length == 0)
            {
                filtering = true;
                peerId.Box.Text = cid;
                filtering = false;
                UpdateHint(peerId);
                filled = true;
                what = "设备 ID";
            }
            if (ccode.Length == 6 && peerCode.Box.Text.Length == 0)
            {
                filtering = true;
                peerCode.Box.Text = ccode;
                filtering = false;
                UpdateHint(peerCode);
                filled = true;
                what = what.Length > 0 ? "设备 ID 和验证码" : "验证码";
            }
            if (filled) ShowToast("已从剪贴板自动填入" + what, 0);
        }

        private void ReadClipboardId()
        {
            string clip = GetClipboardText();
            string cid, ccode;
            ParseClipboardInfo(clip, out cid, out ccode);
            bool hasId = cid.Length == 9;
            bool hasCode = ccode.Length == 6;
            if (hasId || hasCode)
            {
                filtering = true;
                if (hasId) peerId.Box.Text = cid;
                if (hasCode) peerCode.Box.Text = ccode;
                filtering = false;
                if (hasId) UpdateHint(peerId);
                if (hasCode) UpdateHint(peerCode);
                string what = hasId && hasCode ? "设备 ID 和验证码" : (hasId ? "设备 ID" : "验证码");
                ShowToast("已从剪贴板识别并填入" + what, 1);
            }
            else
            {
                ShowToast("剪贴板中没有找到 9 位设备 ID 或 6 位验证码", 2);
            }
        }

        private static string GetClipboardText()
        {
            try { return Clipboard.ContainsText() ? (Clipboard.GetText() ?? "") : ""; }
            catch { return ""; }
        }

        private static void CopyToClipboard(string text)
        {
            try { Clipboard.SetText(text); } catch { }
        }

        // ---------------- Actions ----------------

        private void GoPage(int p)
        {
            if (page == p) return;
            page = p;
            dialogMode = 0;
            recentMenuOpen = false;
            ctxMenuOpen = false;
            ctxMenuId = "";
            if (p == 2) allDevicesScroll = 0;
            if (p == 4) { settingsScroll = 0; settingsMaxScroll = 0; }
            UpdateTooltipReset();
            LayoutInputs();
            Invalidate();
        }

        // ---------------- Unified device list helpers ----------------

        private AccountDeviceEntry FindAccountDevice(string id)
        {
            if (string.IsNullOrEmpty(id) || settings == null || settings.AccountDevices == null) return null;
            for (int i = 0; i < settings.AccountDevices.Count; i++)
            {
                AccountDeviceEntry ad = settings.AccountDevices[i];
                if (ad != null && ad.Id == id) return ad;
            }
            return null;
        }

        private List<SidebarDevice> GetSidebarDevices()
        {
            List<SidebarDevice> list = new List<SidebarDevice>();
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                FavEntry fe = settings.Favorites[i];
                if (fe == null || string.IsNullOrEmpty(fe.Id)) continue;
                bool dup = false;
                for (int j = 0; j < list.Count; j++) if (list[j].Id == fe.Id) { dup = true; break; }
                if (dup) continue;
                SidebarDevice d = new SidebarDevice();
                d.Id = fe.Id;
                d.Name = DeviceDisplayName(fe.Id);
                d.Favorite = true;
                d.Time = "常用设备";
                AccountDeviceEntry ad = FindAccountDevice(fe.Id);
                if (ad != null) { d.Online = ad.Online; d.AccountSynced = true; }
                list.Add(d);
            }
            if (AccountLoggedIn() && settings.AccountDevices != null)
            {
                for (int i = 0; i < settings.AccountDevices.Count; i++)
                {
                    AccountDeviceEntry ad = settings.AccountDevices[i];
                    if (ad == null || string.IsNullOrEmpty(ad.Id) || ad.Id == localId) continue;
                    bool found = false;
                    for (int j = 0; j < list.Count; j++)
                    {
                        if (list[j].Id == ad.Id)
                        {
                            list[j].Online = ad.Online;
                            list[j].AccountSynced = true;
                            found = true;
                            break;
                        }
                    }
                    if (found) continue;
                    SidebarDevice d = new SidebarDevice();
                    d.Id = ad.Id;
                    d.Name = DeviceDisplayName(ad.Id);
                    d.Favorite = false;
                    d.Time = ad.Online ? "同账户 · 在线" : "同账户 · 离线";
                    d.Online = ad.Online;
                    d.AccountSynced = true;
                    list.Add(d);
                }
            }
            for (int i = 0; i < settings.Recent.Count; i++)
            {
                RecentEntry re = settings.Recent[i];
                if (re == null || string.IsNullOrEmpty(re.Id)) continue;
                bool found = false;
                for (int j = 0; j < list.Count; j++)
                {
                    if (list[j].Id == re.Id)
                    {
                        if (!list[j].AccountSynced) list[j].Time = re.Time;
                        found = true;
                        break;
                    }
                }
                if (found) continue;
                SidebarDevice d = new SidebarDevice();
                d.Id = re.Id;
                d.Name = DeviceDisplayName(re.Id);
                d.Favorite = false;
                d.Time = re.Time;
                AccountDeviceEntry ad = FindAccountDevice(re.Id);
                if (ad != null) { d.Online = ad.Online; d.AccountSynced = true; }
                list.Add(d);
            }
            return list;
        }

        private string DeviceDisplayName(string id)
        {
            string custom;
            if (!string.IsNullOrEmpty(id) && settings.Names.TryGetValue(id, out custom))
            {
                string cn = (custom ?? "").Trim();
                if (cn.Length > 0) return cn;
            }
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                FavEntry fe = settings.Favorites[i];
                if (fe != null && fe.Id == id)
                {
                    string n = (fe.Note ?? "").Trim();
                    if (n.Length > 0 && n != "未备注" && n != "最近连接") return n;
                    break;
                }
            }
            AccountDeviceEntry ad = FindAccountDevice(id);
            if (ad != null)
            {
                string an = (ad.Name ?? "").Trim();
                if (an.Length > 0) return an;
            }
            return "设备 " + FormatId(id);
        }

        private bool IsFavoriteId(string id)
        {
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                if (settings.Favorites[i] != null && settings.Favorites[i].Id == id) return true;
            }
            return false;
        }

        private void EnsureSelection()
        {
            List<SidebarDevice> list = GetSidebarDevices();
            bool found = false;
            for (int i = 0; i < list.Count; i++)
            {
                if (list[i].Id == selectedRecentId) { found = true; break; }
            }
            if (!found)
            {
                selectedRecentId = list.Count > 0 ? list[0].Id : "";
                recentMenuOpen = false;
            }
        }

        private void SelectDevice(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            selectedRecentId = id;
            recentMenuOpen = false;
            ctxMenuOpen = false;
            ctxMenuId = "";
            if (page != 0)
            {
                page = 0;
                dialogMode = 0;
                UpdateTooltipReset();
                LayoutInputs();
            }
            Invalidate();
        }

        private void ToggleFavoriteForDevice(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            if (IsFavoriteId(id))
            {
                RemoveFavorite(id);
            }
            else
            {
                settings.Favorites.Insert(0, new FavEntry(id, "常用设备"));
                settings.Save();
                ShowToast("已添加到常用设备", 1);
                Invalidate();
            }
        }

        private void RemoveDeviceCompletely(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            for (int i = settings.Favorites.Count - 1; i >= 0; i--)
                if (settings.Favorites[i] != null && settings.Favorites[i].Id == id) settings.Favorites.RemoveAt(i);
            for (int i = settings.Recent.Count - 1; i >= 0; i--)
                if (settings.Recent[i] != null && settings.Recent[i].Id == id) settings.Recent.RemoveAt(i);
            settings.Names.Remove(id);
            settings.Codes.Remove(id);
            settings.Save();
            recentMenuOpen = false;
            ctxMenuOpen = false;
            ctxMenuId = "";
            EnsureSelection();
            ShowToast("已从设备列表中移除", 0);
            Invalidate();
        }

        private void SetTheme(bool darkMode)
        {
            if (dark == darkMode) return;
            dark = darkMode;
            settings.Dark = dark;
            settings.Save();
            StyleInputs();
            Invalidate();
            ShowToast(dark ? "已切换到黑夜皮肤" : "已切换到白天皮肤", 1);
        }

        private void ToggleAllowAssist()
        {
            bool on = !allowAssist;
            allowAssist = on;
            settings.AutoAssist = on;
            settings.Save();
            if (on)
            {
                localPwd = "";
                engineState = "starting";
                engineDetail = "正在启动远程协助…";
                host.SetAssist(true);
                ShowToast("已开启远程协助", 1);
            }
            else
            {
                engineState = "paused";
                engineDetail = "已暂停远程协助";
                localPwd = "";
                host.SetAssist(false);
                AccountUnbindCurrentDeviceAsync();
                ShowToast("已暂停远程协助", 0);
            }
            Invalidate();
        }

        private void CopyShareInfo()
        {
            if (localId.Length != 9 || localPwd.Length == 0)
            {
                ShowToast("设备信息尚未就绪，请稍候", 2);
                return;
            }
            string txt = "CrossDesk 远程协助\r\n设备ID：" + localId + "\r\n连接密码：" + (settings.ShowPassword ? localPwd : "（已隐藏，请在本机查看）");
            CopyToClipboard(txt);
            ShowToast("已复制设备 ID 和验证码", 1);
        }

        private void CopyLocalId()
        {
            if (localId.Length != 9) { ShowToast("设备 ID 尚未就绪", 2); return; }
            CopyToClipboard(localId);
            ShowToast("已复制本设备 ID", 1);
        }

        private void CopyLocalPwd()
        {
            if (localPwd.Length == 0) { ShowToast("验证码尚未就绪", 2); return; }
            CopyToClipboard(localPwd);
            ShowToast("已复制本设备验证码", 1);
        }

        private void ToggleShowPassword()
        {
            settings.ShowPassword = !settings.ShowPassword;
            settings.Save();
            Invalidate();
        }

        private void RefreshPassword()
        {
            if (refreshingPwd) return;
            if (engineState != "online" || !allowAssist)
            {
                ShowToast("远程引擎尚未就绪，请稍候", 2);
                return;
            }
            string np = EngineHost.GeneratePassword();
            refreshingPwd = true;
            Invalidate();
            Thread t = new Thread(delegate()
            {
                host.RefreshPassword(np, delegate(bool ok, string err)
                {
                    PostToUi(delegate
                    {
                        refreshingPwd = false;
                        if (ok)
                        {
                            localPwd = np;
                            ScheduleAccountSync(true);
                            ShowToast("验证码已刷新", 1);
                        }
                        else
                        {
                            ShowToast("刷新失败：" + err, 2);
                        }
                        Invalidate();
                    });
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void OpenEditPasswordDialog()
        {
            if (localPwd.Length == 0)
            {
                ShowToast("验证码尚未就绪，请稍候", 2);
                return;
            }
            dialogMode = 1;
            dialogError = "";
            dialogBusy = false;
            filtering = true;
            dialogCode.Box.Text = "";
            filtering = false;
            LayoutInputs();
            dialogCode.Box.Focus();
            Invalidate();
        }

        private void CloseDialog()
        {
            if (dialogBusy) return;
            dialogMode = 0;
            renameTargetId = "";
            dialogError = "";
            if (accountPass != null && accountPass.Box.Text.Length > 0)
            {
                filtering = true; accountPass.Box.Text = ""; filtering = false;
            }
            LayoutInputs();
            Invalidate();
        }

        private void OpenRenameDialog(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            dialogMode = 2;
            renameTargetId = id;
            dialogError = "";
            dialogBusy = false;
            string cur = "";
            string tmp;
            if (settings.Names.TryGetValue(id, out tmp)) cur = (tmp ?? "").Trim();
            filtering = true;
            renameBox.Box.Text = cur;
            filtering = false;
            LayoutInputs();
            try { renameBox.Box.Focus(); renameBox.Box.SelectAll(); } catch { }
            Invalidate();
        }

        private void SaveRenameDialog()
        {
            if (dialogMode != 2 || string.IsNullOrEmpty(renameTargetId)) return;
            string id = renameTargetId;
            string nm = (renameBox.Box.Text ?? "").Trim();
            if (nm.Length > 12) nm = nm.Substring(0, 12);
            if (nm.Length == 0) settings.Names.Remove(id);
            else settings.Names[id] = nm;
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                FavEntry fe = settings.Favorites[i];
                if (fe != null && fe.Id == id) fe.Note = nm.Length > 0 ? nm : "未备注";
            }
            AccountDeviceEntry ad = FindAccountDevice(id);
            if (ad != null)
            {
                ad.Alias = nm;
                if (nm.Length > 0) ad.Name = nm;
                else if ((ad.MachineName ?? "").Trim().Length > 0) ad.Name = ad.MachineName.Trim();
                else ad.Name = "";
            }
            settings.Save();
            dialogMode = 0;
            renameTargetId = "";
            dialogError = "";
            filtering = true;
            renameBox.Box.Text = "";
            filtering = false;
            UpdateHint(renameBox);
            LayoutInputs();
            if (AccountLoggedIn()) AccountRenameDeviceAsync(id, nm);
            ShowToast(nm.Length > 0 ? "设备已重命名为“" + nm + "”" : "已恢复默认设备名称", 1);
            Invalidate();
        }

        private void CloseContextMenu()
        {
            if (!ctxMenuOpen) return;
            ctxMenuOpen = false;
            ctxMenuId = "";
            hoverKey = "";
            tooltipShownFor = "";
            Invalidate();
        }

        private string ContextDeviceIdFromHit(HitRegion h)
        {
            if (h == null || string.IsNullOrEmpty(h.Key)) return "";
            if (h.Key.StartsWith("side_dev_", StringComparison.Ordinal))
            {
                int idx;
                List<SidebarDevice> devs = GetSidebarDevices();
                if (int.TryParse(h.Key.Substring("side_dev_".Length), out idx) && idx >= 0 && idx < devs.Count) return devs[idx].Id;
            }
            else if (h.Key.StartsWith("all_card_go_", StringComparison.Ordinal))
            {
                return h.Key.Substring("all_card_go_".Length);
            }
            else if (h.Key.StartsWith("all_card_del_", StringComparison.Ordinal))
            {
                return h.Key.Substring("all_card_del_".Length);
            }
            else if (h.Key.StartsWith("all_card_", StringComparison.Ordinal))
            {
                return h.Key.Substring("all_card_".Length);
            }
            return "";
        }

        private void SavePasswordDialog()
        {
            if (dialogMode != 1 || dialogBusy) return;
            string code = (dialogCode.Box.Text ?? "").Trim().ToUpperInvariant();
            if (!Regex.IsMatch(code, "^[A-Z0-9]{6}$"))
            {
                dialogError = "请输入 6 位字母或数字验证码";
                Invalidate();
                return;
            }
            if (engineState != "online" || !allowAssist)
            {
                dialogError = "远程引擎尚未就绪，请稍候重试";
                Invalidate();
                return;
            }
            dialogBusy = true;
            dialogError = "";
            Invalidate();
            Thread t = new Thread(delegate()
            {
                host.RefreshPassword(code, delegate(bool ok, string err)
                {
                    PostToUi(delegate
                    {
                        dialogBusy = false;
                        if (ok)
                        {
                            localPwd = code;
                            dialogMode = 0;
                            dialogError = "";
                            LayoutInputs();
                            ShowToast("验证码已修改", 1);
                        }
                        else
                        {
                            dialogError = "修改失败：" + err;
                        }
                        Invalidate();
                    });
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void AddRecent(string id)
        {
            for (int i = settings.Recent.Count - 1; i >= 0; i--)
            {
                if (settings.Recent[i].Id == id) settings.Recent.RemoveAt(i);
            }
            string time = DateTime.Now.ToString("yyyy-MM-dd HH:mm");
            settings.Recent.Insert(0, new RecentEntry(id, time));
            while (settings.Recent.Count > 8) settings.Recent.RemoveAt(settings.Recent.Count - 1);
            settings.Save();
        }

        private void ClearRecent()
        {
            settings.Recent.Clear();
            settings.Save();
            EnsureSelection();
            Invalidate();
            ShowToast("已清空最近连接记录", 0);
        }

        private void UseRecent(string id)
        {
            filtering = true;
            peerId.Box.Text = id;
            filtering = false;
            UpdateHint(peerId);
            recentMenuOpen = false;
            selectedRecentId = id;
            page = 1;
            dialogMode = 0;
            LayoutInputs();
            Invalidate();
            try { peerCode.Box.Focus(); } catch { }
        }

        private void AddFavoriteFromRecent(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                if (settings.Favorites[i].Id == id)
                {
                    ShowToast("该设备已在收藏设备中", 0);
                    return;
                }
            }
            settings.Favorites.Add(new FavEntry(id, "最近连接"));
            settings.Save();
            ShowToast("已添加到收藏设备", 1);
        }

        private void RemoveRecentRecord(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            for (int j = settings.Recent.Count - 1; j >= 0; j--)
                if (settings.Recent[j].Id == id) settings.Recent.RemoveAt(j);
            settings.Save();
            EnsureSelection();
            recentMenuOpen = false;
            Invalidate();
            ShowToast("已删除该连接记录", 0);
        }

        private void AddFavorite()
        {
            string id = (favId.Box.Text ?? "").Trim();
            string note = (favNote.Box.Text ?? "").Trim();
            if (!Regex.IsMatch(id, "^[0-9]{9}$"))
            {
                ShowToast("请输入正确的 9 位设备 ID", 2);
                return;
            }
            for (int i = 0; i < settings.Favorites.Count; i++)
            {
                if (settings.Favorites[i].Id == id)
                {
                    settings.Favorites[i].Note = note;
                    settings.Save();
                    filtering = true; favId.Box.Text = ""; favNote.Box.Text = ""; filtering = false;
                    UpdateHint(favId); UpdateHint(favNote);
                    Invalidate();
                    ShowToast("已更新收藏设备备注", 1);
                    return;
                }
            }
            settings.Favorites.Insert(0, new FavEntry(id, note.Length > 0 ? note : "未备注"));
            settings.Save();
            filtering = true; favId.Box.Text = ""; favNote.Box.Text = ""; filtering = false;
            UpdateHint(favId); UpdateHint(favNote);
            Invalidate();
            ShowToast("已添加到收藏设备", 1);
        }

        private void RemoveFavorite(string id)
        {
            for (int i = settings.Favorites.Count - 1; i >= 0; i--)
            {
                if (settings.Favorites[i].Id == id) settings.Favorites.RemoveAt(i);
            }
            settings.Save();
            EnsureSelection();
            Invalidate();
            ShowToast("已移除收藏设备", 0);
        }

        private string GetSavedCode(string id)
        {
            if (string.IsNullOrEmpty(id)) return "";
            string code;
            if (settings.Codes.TryGetValue(id, out code))
            {
                string c = (code ?? "").Trim().ToUpperInvariant();
                if (Regex.IsMatch(c, "^[A-Z0-9]{6}$")) return c;
            }
            return "";
        }

        private void RememberCode(string id, string code)
        {
            if (!Regex.IsMatch(id ?? "", "^[0-9]{9}$")) return;
            string c = (code ?? "").Trim().ToUpperInvariant();
            if (!Regex.IsMatch(c, "^[A-Z0-9]{6}$")) return;
            settings.Codes[id] = c;
            settings.Save();
        }

        private void ForgetCode(string id, string expected)
        {
            if (string.IsNullOrEmpty(id)) return;
            string cur;
            if (!settings.Codes.TryGetValue(id, out cur)) return;
            if (expected != null && !string.Equals((cur ?? "").Trim(), (expected ?? "").Trim(), StringComparison.OrdinalIgnoreCase)) return;
            settings.Codes.Remove(id);
            settings.Save();
        }

        private void ConnectFavorite(string id)
        {
            if (string.IsNullOrEmpty(id)) return;
            if (connecting)
            {
                ShowToast("正在连接中，请稍候…", 0);
                return;
            }
            if (accountLookupBusy)
            {
                ShowToast("正在获取同账户免密凭据，请稍候…", 0);
                return;
            }
            string savedCode = GetSavedCode(id);
            if (AccountLoggedIn())
            {
                string target = id;
                accountLookupBusy = true;
                ShowToast("正在获取同账户免密凭据…", 0);
                Invalidate();
                TryAccountPassword(target, delegate(string pwd, string err)
                {
                    PostToUi(delegate
                    {
                        accountLookupBusy = false;
                        if (pwd.Length == 6)
                        {
                            filtering = true;
                            peerId.Box.Text = target;
                            peerCode.Box.Text = pwd;
                            filtering = false;
                            UpdateHint(peerId);
                            UpdateHint(peerCode);
                            recentMenuOpen = false;
                            selectedRecentId = target;
                            StartConnect();
                            return;
                        }
                        if (savedCode.Length == 6)
                        {
                            filtering = true;
                            peerId.Box.Text = target;
                            peerCode.Box.Text = savedCode;
                            filtering = false;
                            UpdateHint(peerId);
                            UpdateHint(peerCode);
                            recentMenuOpen = false;
                            selectedRecentId = target;
                            StartConnect();
                            return;
                        }
                        UseRecent(target);
                        Invalidate();
                        ShowToast("未找到同账户在线设备，请填写 6 位验证码后连接", 0);
                    });
                });
                return;
            }
            if (savedCode.Length == 6)
            {
                filtering = true;
                peerId.Box.Text = id;
                peerCode.Box.Text = savedCode;
                filtering = false;
                UpdateHint(peerId);
                UpdateHint(peerCode);
                recentMenuOpen = false;
                selectedRecentId = id;
                StartConnect();
                return;
            }
            UseRecent(id);
            ShowToast("请填入验证码后连接", 0);
        }

        // ---------------- Account / same-account passwordless remote ----------------

        private bool AccountLoggedIn()
        {
            return settings != null && !string.IsNullOrEmpty(settings.AccountToken) && !string.IsNullOrEmpty(settings.AccountUser);
        }

        private string AccountApiBase()
        {
            string s = (settings != null ? settings.ServerHost : "") ?? "";
            s = s.Trim();
            if (s.Length == 0 || string.Equals(s, "public", StringComparison.OrdinalIgnoreCase)) return "";
            int slash = s.IndexOf('/');
            if (slash >= 0) s = s.Substring(0, slash);
            string host = s;
            int colon = s.LastIndexOf(':');
            if (colon > 0 && s.IndexOf(':') == colon) host = s.Substring(0, colon);
            if (host.Length == 0) return "";
            return "https://" + host + ":28043/account/";
        }

        private void AccountInitTls()
        {
            if (accountTlsInstalled) return;
            accountTlsInstalled = true;
            try
            {
                // .NET Framework 4 defaults to TLS 1.0 unless explicitly enabled; nginx serves TLS 1.2/1.3.
                ServicePointManager.SecurityProtocol = (SecurityProtocolType)240 | (SecurityProtocolType)768 | (SecurityProtocolType)3072;
                ServicePointManager.ServerCertificateValidationCallback = AccountCertValidation;
            }
            catch { }
        }

        private static bool AccountCertValidation(object sender, X509Certificate certificate, X509Chain chain, SslPolicyErrors errors)
        {
            if (errors == SslPolicyErrors.None) return true;
            if ((errors & SslPolicyErrors.RemoteCertificateNotAvailable) != 0) return false;
            if ((errors & SslPolicyErrors.RemoteCertificateNameMismatch) != 0) return false;
            try
            {
                X509Certificate2 cert = certificate as X509Certificate2;
                if (cert == null) cert = new X509Certificate2(certificate);
                using (Stream rs = typeof(MainForm).Assembly.GetManifestResourceStream("root.cer"))
                {
                    if (rs == null) return false;
                    byte[] raw = new byte[rs.Length];
                    int off = 0;
                    while (off < raw.Length)
                    {
                        int n = rs.Read(raw, off, raw.Length - off);
                        if (n <= 0) break;
                        off += n;
                    }
                    X509Certificate2 root = new X509Certificate2(raw);
                    using (X509Chain c = new X509Chain())
                    {
                        c.ChainPolicy.RevocationMode = X509RevocationMode.NoCheck;
                        c.ChainPolicy.VerificationFlags = X509VerificationFlags.AllowUnknownCertificateAuthority;
                        c.ChainPolicy.ExtraStore.Add(root);
                        if (!c.Build(cert)) return false;
                        bool rootFound = false;
                        foreach (X509ChainElement el in c.ChainElements)
                        {
                            byte[] er = el.Certificate.RawData;
                            if (er.Length != root.RawData.Length) continue;
                            bool eq = true;
                            for (int i = 0; i < er.Length; i++)
                            {
                                if (er[i] != root.RawData[i]) { eq = false; break; }
                            }
                            if (eq) { rootFound = true; break; }
                        }
                        return rootFound;
                    }
                }
            }
            catch { return false; }
        }

        private static string JsonEscape(string s)
        {
            return (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\r", " ").Replace("\n", " ");
        }

        private static string AccountRequest(string baseUrl, string relative, string method, string jsonBody, string token, out int status)
        {
            status = 0;
            string url = baseUrl + relative;
            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Method = method;
            req.Proxy = null;
            req.Timeout = 12000;
            req.ReadWriteTimeout = 15000;
            req.Accept = "application/json";
            req.CachePolicy = new System.Net.Cache.RequestCachePolicy(System.Net.Cache.RequestCacheLevel.NoCacheNoStore);
            if (!string.IsNullOrEmpty(token)) req.Headers["Authorization"] = "Bearer " + token;
            if (jsonBody != null)
            {
                byte[] bytes = Encoding.UTF8.GetBytes(jsonBody);
                req.ContentType = "application/json; charset=utf-8";
                req.ContentLength = bytes.Length;
                using (Stream s = req.GetRequestStream()) s.Write(bytes, 0, bytes.Length);
            }
            try
            {
                using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
                {
                    status = (int)resp.StatusCode;
                    using (StreamReader sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
                        return sr.ReadToEnd();
                }
            }
            catch (WebException we)
            {
                HttpWebResponse resp = we.Response as HttpWebResponse;
                if (resp == null) throw new Exception("无法连接账户服务，请检查网络和服务端配置");
                using (resp)
                {
                    status = (int)resp.StatusCode;
                    using (StreamReader sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
                        return sr.ReadToEnd();
                }
            }
        }

        private static string AccountError(string body, int status)
        {
            string e = JsonValue(body ?? "", "error");
            if (e.Length > 0) return e;
            if (status == 401) return "登录已失效，请重新登录";
            if (status == 404) return "账户服务不可用（HTTP 404），请确认自建服务器已部署账户服务";
            if (status == 409) return "用户名已被注册";
            if (status == 400) return "填写的信息格式不正确";
            return "账户服务异常（HTTP " + status + "）";
        }

        private void OpenAccountDialog()
        {
            dialogMode = 7;
            dialogError = "";
            accountError = "";
            accountBusyCheckReset();
            if (!AccountLoggedIn())
            {
                filtering = true;
                accountPass.Box.Text = "";
                if (accountUser.Box.Text.Length == 0 && settings.AccountUser.Length > 0) accountUser.Box.Text = settings.AccountUser;
                filtering = false;
            }
            LayoutInputs();
            if (!AccountLoggedIn())
            {
                try { accountUser.Box.Focus(); accountUser.Box.SelectAll(); } catch { }
            }
            Invalidate();
        }

        private void accountBusyCheckReset()
        {
            // Account dialog reuses dialogBusy for async login/logout operations.
            dialogBusy = false;
        }

        private void AccountSetMode(bool register)
        {
            if (dialogBusy) return;
            accountIsRegister = register;
            accountError = "";
            Invalidate();
        }

        private void AccountSubmit()
        {
            if (dialogBusy || AccountLoggedIn()) return;
            string username = (accountUser.Box.Text ?? "").Trim();
            string password = accountPass.Box.Text ?? "";
            if (!Regex.IsMatch(username, "^[A-Za-z0-9_.-]{3,24}$"))
            {
                accountError = "用户名需为 3-24 位字母、数字、下划线、点或短横线";
                Invalidate();
                return;
            }
            if (password.Length < 6 || password.Length > 72)
            {
                accountError = "密码长度需为 6-72 位";
                Invalidate();
                return;
            }
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0)
            {
                accountError = "当前为公共服务器，账户登录仅支持自建服务器（设置→公网服务端配置）";
                Invalidate();
                return;
            }
            AccountInitTls();
            bool register = accountIsRegister;
            dialogBusy = true;
            accountError = "";
            Invalidate();
            Thread t = new Thread(delegate()
            {
                string err = "";
                string user = username;
                string tok = "";
                try
                {
                    string body = "{\"username\":\"" + JsonEscape(username) + "\",\"password\":\"" + JsonEscape(password) + "\"}";
                    int st = 0;
                    string resp = AccountRequest(baseUrl, register ? "register" : "login", "POST", body, "", out st);
                    if (st >= 200 && st < 300)
                    {
                        tok = JsonValue(resp, "token");
                        string u = JsonValue(resp, "username");
                        if (u.Length > 0) user = u;
                        if (tok.Length == 0) err = "账户服务返回数据异常";
                    }
                    else err = AccountError(resp, st);
                }
                catch (Exception ex) { err = ex.Message; }
                PostToUi(delegate
                {
                    dialogBusy = false;
                    if (err.Length == 0 && tok.Length > 0)
                    {
                        settings.AccountUser = user;
                        settings.AccountToken = tok;
                        if (settings.AccountDevices == null) settings.AccountDevices = new List<AccountDeviceEntry>();
                        settings.AccountDevices.Clear();
                        settings.Save();
                        filtering = true;
                        accountPass.Box.Text = "";
                        filtering = false;
                        UpdateHint(accountPass);
                        accountError = "";
                        nextAccountHeartbeat = DateTime.MinValue;
                        lastAccountSyncAt = DateTime.MinValue;
                        nextAccountListRefresh = DateTime.MinValue;
                        ShowToast("已登录：" + user + "，正在同步“我的设备”", 1);
                        ScheduleAccountSync(true);
                        RefreshAccountDevicesAsync();
                    }
                    else
                    {
                        accountError = err.Length > 0 ? err : "登录失败，请重试";
                    }
                    LayoutInputs();
                    Invalidate();
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void AccountLogout()
        {
            if (dialogBusy) return;
            string baseUrl = AccountApiBase();
            string token = settings.AccountToken ?? "";
            string did = localId;
            dialogBusy = true;
            accountError = "";
            Invalidate();
            Thread t = new Thread(delegate()
            {
                try
                {
                    if (baseUrl.Length > 0 && token.Length > 0)
                    {
                        if (did.Length == 9)
                        {
                            try { int st; AccountRequest(baseUrl, "device?device_id=" + did, "DELETE", null, token, out st); } catch { }
                        }
                        try { int st; AccountRequest(baseUrl, "logout", "POST", "{}", token, out st); } catch { }
                    }
                }
                catch { }
                PostToUi(delegate
                {
                    settings.AccountUser = "";
                    settings.AccountToken = "";
                    if (settings.AccountDevices != null) settings.AccountDevices.Clear();
                    settings.Save();
                    EnsureSelection();
                    dialogBusy = false;
                    accountError = "";
                    accountIsRegister = false;
                    nextAccountHeartbeat = DateTime.MinValue;
                    lastAccountSyncAt = DateTime.MinValue;
                    nextAccountListRefresh = DateTime.MinValue;
                    filtering = true;
                    accountPass.Box.Text = "";
                    filtering = false;
                    ShowToast("已退出账户，同账户免密已关闭", 0);
                    LayoutInputs();
                    try { accountUser.Box.Focus(); accountUser.Box.SelectAll(); } catch { }
                    Invalidate();
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void ScheduleAccountSync(bool force)
        {
            if (!AccountLoggedIn() || accountSyncBusy) return;
            if (!allowAssist || engineState != "online") return;
            if (localId.Length != 9 || localPwd.Length != 6) return;
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0) return;
            if (!force && (DateTime.Now - lastAccountSyncAt).TotalSeconds < 4) return;
            AccountInitTls();
            accountSyncBusy = true;
            lastAccountSyncAt = DateTime.Now;
            string token = settings.AccountToken;
            string did = localId;
            string pwd = localPwd;
            string name = Environment.MachineName;
            Thread t = new Thread(delegate()
            {
                try
                {
                    string body = "{\"device_id\":\"" + JsonEscape(did) + "\",\"device_name\":\"" + JsonEscape(name) + "\",\"password\":\"" + JsonEscape(pwd) + "\"}";
                    int st = 0;
                    AccountRequest(baseUrl, "device", "POST", body, token, out st);
                }
                catch { }
                PostToUi(delegate
                {
                    accountSyncBusy = false;
                    Invalidate();
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void RefreshAccountDevicesAsync()
        {
            if (!AccountLoggedIn() || accountListBusy) return;
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0) return;
            AccountInitTls();
            accountListBusy = true;
            string token = settings.AccountToken;
            string user = settings.AccountUser;
            Thread t = new Thread(delegate()
            {
                List<AccountDeviceEntry> list = null;
                try
                {
                    int st = 0;
                    string resp = AccountRequest(baseUrl, "devices", "GET", null, token, out st);
                    if (st >= 200 && st < 300) list = ParseAccountDevices(resp);
                }
                catch { }
                PostToUi(delegate
                {
                    accountListBusy = false;
                    if (!AccountLoggedIn() || !string.Equals(settings.AccountUser, user, StringComparison.Ordinal) || !string.Equals(settings.AccountToken, token, StringComparison.Ordinal)) return;
                    if (list != null)
                    {
                        ApplyAccountDevices(list);
                        nextAccountListRefresh = DateTime.Now.AddSeconds(10);
                    }
                    else
                    {
                        nextAccountListRefresh = DateTime.Now.AddSeconds(8);
                    }
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private static List<AccountDeviceEntry> ParseAccountDevices(string json)
        {
            List<AccountDeviceEntry> list = new List<AccountDeviceEntry>();
            if (string.IsNullOrEmpty(json)) return list;
            MatchCollection ms = Regex.Matches(json, "\\{[^{}]*\"device_id\"[^{}]*\\}");
            foreach (Match m in ms)
            {
                string b = m.Value;
                string id = JsonValue(b, "device_id").Trim();
                if (!Regex.IsMatch(id, "^[0-9]{9}$")) continue;
                string alias = JsonValue(b, "alias").Trim();
                string machine = JsonValue(b, "machine_name").Trim();
                string name = JsonValue(b, "device_name").Trim();
                if (name.Length == 0) name = alias.Length > 0 ? alias : machine;
                AccountDeviceEntry e = new AccountDeviceEntry();
                e.Id = id;
                e.Name = name;
                e.MachineName = machine;
                e.Alias = alias;
                e.Online = JsonBool(b, "online");
                e.LastSeen = JsonLong(b, "last_seen");
                list.Add(e);
            }
            return list;
        }

        private void ApplyAccountDevices(List<AccountDeviceEntry> fetched)
        {
            if (settings.AccountDevices == null) settings.AccountDevices = new List<AccountDeviceEntry>();
            Dictionary<string, AccountDeviceEntry> oldMap = new Dictionary<string, AccountDeviceEntry>();
            for (int i = 0; i < settings.AccountDevices.Count; i++)
            {
                AccountDeviceEntry old = settings.AccountDevices[i];
                if (old != null && !string.IsNullOrEmpty(old.Id)) oldMap[old.Id] = old;
            }
            bool changed = fetched.Count != settings.AccountDevices.Count;
            bool namesChanged = false;
            List<AccountDeviceEntry> next = new List<AccountDeviceEntry>();
            for (int i = 0; i < fetched.Count && i < 40; i++)
            {
                AccountDeviceEntry e = fetched[i];
                if (e == null || !Regex.IsMatch(e.Id ?? "", "^[0-9]{9}$")) continue;
                e.Alias = (e.Alias ?? "").Trim();
                if (e.Alias.Length > 12) e.Alias = e.Alias.Substring(0, 12);
                if (e.Name == null) e.Name = "";
                e.Name = e.Name.Trim();
                if (e.Name.Length > 40) e.Name = e.Name.Substring(0, 40);
                AccountDeviceEntry old = null;
                oldMap.TryGetValue(e.Id, out old);
                string oldAlias = old != null ? (old.Alias ?? "").Trim() : "";
                if (e.Alias.Length > 0)
                {
                    string curName;
                    if (!settings.Names.TryGetValue(e.Id, out curName) || (curName ?? "").Trim() != e.Alias)
                    {
                        settings.Names[e.Id] = e.Alias;
                        namesChanged = true;
                    }
                }
                else if (oldAlias.Length > 0)
                {
                    string curName;
                    if (settings.Names.TryGetValue(e.Id, out curName) && (curName ?? "").Trim() == oldAlias)
                    {
                        settings.Names.Remove(e.Id);
                        namesChanged = true;
                    }
                }
                if (old == null || old.Name != e.Name || old.MachineName != e.MachineName || old.Alias != e.Alias || old.Online != e.Online || old.LastSeen != e.LastSeen)
                    changed = true;
                next.Add(e);
            }
            if (next.Count != fetched.Count && fetched.Count <= 40) changed = true;
            settings.AccountDevices = next;
            if (changed || namesChanged)
            {
                settings.Save();
                EnsureSelection();
                Invalidate();
            }
        }

        private void AccountRenameDeviceAsync(string id, string name)
        {
            if (!AccountLoggedIn() || !Regex.IsMatch(id ?? "", "^[0-9]{9}$")) return;
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0) return;
            AccountInitTls();
            string token = settings.AccountToken;
            string user = settings.AccountUser;
            string nm = (name ?? "").Trim();
            if (nm.Length > 12) nm = nm.Substring(0, 12);
            string did = id;
            Thread t = new Thread(delegate()
            {
                int st = 0;
                try
                {
                    string body = "{\"device_id\":\"" + JsonEscape(did) + "\",\"name\":\"" + JsonEscape(nm) + "\"}";
                    AccountRequest(baseUrl, "device/rename", "POST", body, token, out st);
                }
                catch { st = 0; }
                PostToUi(delegate
                {
                    if (!AccountLoggedIn() || !string.Equals(settings.AccountUser, user, StringComparison.Ordinal)) return;
                    if (st >= 200 && st < 300)
                    {
                        AccountDeviceEntry ad = FindAccountDevice(did);
                        if (ad != null)
                        {
                            ad.Alias = nm;
                            ad.Name = nm.Length > 0 ? nm : (ad.MachineName ?? "").Trim();
                            settings.Save();
                            nextAccountListRefresh = DateTime.MinValue;
                            Invalidate();
                        }
                    }
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        private void AccountUnbindCurrentDeviceAsync()
        {
            if (!AccountLoggedIn() || localId.Length != 9) return;
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0) return;
            string token = settings.AccountToken;
            string did = localId;
            Thread t = new Thread(delegate()
            {
                try
                {
                    int st;
                    AccountRequest(baseUrl, "device?device_id=" + did, "DELETE", null, token, out st);
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private void TryAccountPassword(string id, Action<string, string> done)
        {
            if (!AccountLoggedIn() || !Regex.IsMatch(id ?? "", "^[0-9]{9}$"))
            {
                done("", "");
                return;
            }
            string baseUrl = AccountApiBase();
            if (baseUrl.Length == 0)
            {
                done("", "账户服务不可用");
                return;
            }
            AccountInitTls();
            string token = settings.AccountToken;
            Thread t = new Thread(delegate()
            {
                string pwd = "";
                string err = "";
                try
                {
                    int st = 0;
                    string resp = AccountRequest(baseUrl, "device?device_id=" + id, "GET", null, token, out st);
                    if (st >= 200 && st < 300)
                    {
                        pwd = JsonValue(resp, "password").Trim().ToUpperInvariant();
                        if (!Regex.IsMatch(pwd, "^[A-Z0-9]{6}$"))
                        {
                            pwd = "";
                            err = "账户服务返回的验证码无效";
                        }
                    }
                    else err = AccountError(resp, st);
                }
                catch (Exception ex) { err = ex.Message; }
                done(pwd, err);
            });
            t.IsBackground = true;
            t.Start();
        }

        private void StartConnect()
        {
            if (connecting) return;
            string id = (peerId.Box.Text ?? "").Trim();
            string code = (peerCode.Box.Text ?? "").Trim().ToUpperInvariant();
            if (!Regex.IsMatch(id, "^[0-9]{9}$"))
            {
                ShowToast("请输入正确的 9 位设备 ID", 2);
                try { peerId.Box.Focus(); } catch { }
                return;
            }
            if (!Regex.IsMatch(code, "^[A-Z0-9]{6}$"))
            {
                if (AccountLoggedIn())
                {
                    if (accountLookupBusy) return;
                    accountLookupBusy = true;
                    ShowToast("正在获取同账户免密凭据…", 0);
                    Invalidate();
                    string target = id;
                    TryAccountPassword(target, delegate(string acctPwd, string err)
                    {
                        PostToUi(delegate
                        {
                            accountLookupBusy = false;
                            if (acctPwd.Length == 6)
                            {
                                filtering = true;
                                peerCode.Box.Text = acctPwd;
                                filtering = false;
                                UpdateHint(peerCode);
                                StartConnect();
                            }
                            else
                            {
                                ShowToast("同账户下未找到在线设备，请手动输入 6 位验证码", 2);
                                Invalidate();
                            }
                        });
                    });
                    return;
                }
                ShowToast("请输入 6 位字母或数字验证码", 2);
                try { peerCode.Box.Focus(); } catch { }
                return;
            }
            if (localId.Length == 9 && id == localId)
            {
                ShowToast("不能连接本机设备 ID，请输入对方设备 ID", 2);
                return;
            }
            if (allowAssist == false)
            {
                // The engine is required for outbound sessions too; turn it on automatically.
                allowAssist = true;
                settings.AutoAssist = true;
                settings.Save();
                engineState = "starting";
                engineDetail = "正在启动远程引擎…";
                host.SetAssist(true);
            }
            host.ReclaimEngine();
            AddRecent(id);
            pendingRemoteExistingWindows = GetRemoteWindows();
            string savedCode = GetSavedCode(id);
            bool autoSaved = savedCode.Length == 6 && savedCode == code;
            connecting = true;
            Invalidate();
            ShowToast("正在连接 " + FormatId(id) + "，请稍候…", 0);

            string peer = id;
            string pwd = code;
            Thread t = new Thread(delegate()
            {
                int deadline = Environment.TickCount + 26000;
                while (!host.IsOnline && Environment.TickCount < deadline) Thread.Sleep(250);
                if (!host.IsOnline)
                {
                    PostToUi(delegate
                    {
                        connecting = false;
                        ShowToast("远程引擎尚未就绪，请稍后重试", 2);
                        Invalidate();
                    });
                    return;
                }
                host.BeginConnectUi(0, 0);
                IntPtr hwnd = host.MainHwnd;
                string err = EngineUi.Connect(hwnd, peer, pwd, 18000);
                host.EndConnectUi();
                PostToUi(delegate
                {
                    connecting = false;
                    if (err.Length == 0)
                    {
                        RememberCode(peer, pwd);
                        filtering = true; peerCode.Box.Text = ""; filtering = false;
                        UpdateHint(peerCode);
                        BeginRemoteTitleSync(peer);
                        ShowToast("已发起连接，正在进入远程桌面…", 1);
                        Invalidate();
                        if (WindowState != FormWindowState.Minimized) WindowState = FormWindowState.Minimized;
                    }
                    else
                    {
                        if (autoSaved)
                        {
                            ForgetCode(peer, pwd);
                            UseRecent(peer);
                        }
                        ShowToast(err, 2);
                        Invalidate();
                    }
                });
            });
            t.SetApartmentState(ApartmentState.STA);
            t.IsBackground = true;
            t.Start();
        }

        private void ShowToast(string text, int kind)
        {
            toastText = text ?? "";
            toastKind = kind;
            toastUntil = Environment.TickCount + 2800;
            Invalidate();
        }

        private void UpdateTooltipReset()
        {
            hoverKey = "";
            tooltipShownFor = "";
            pressedKey = "";
            Cursor = Cursors.Default;
        }

        private void RevealEngineWindow()
        {
            SwitchToDefaultUi();
        }

        private void SwitchToDefaultUi()
        {
            if (engineState != "online")
            {
                ShowToast("远程引擎尚未就绪", 2);
                return;
            }
            if (defaultUiMode) return;
            defaultUiMode = true;
            host.RevealEngine();
            try
            {
                if (switchPill == null) switchPill = new SwitchBackPill(delegate { SwitchToUuUi(); });
                switchPill.ShowPill();
            }
            catch { }
            Hide();
            ShowInTaskbar = false;
        }

        private void SwitchToUuUi()
        {
            if (!defaultUiMode)
            {
                RestoreFromTray();
                return;
            }
            defaultUiMode = false;
            try { if (switchPill != null) switchPill.HidePill(); } catch { }
            host.HideEngine();
            Show();
            ShowInTaskbar = true;
            if (WindowState == FormWindowState.Minimized) WindowState = FormWindowState.Normal;
            Activate();
            SetForegroundWindow(Handle);
            Invalidate();
        }

        public void ToggleInterfaceMode()
        {
            if (defaultUiMode) SwitchToUuUi();
            else SwitchToDefaultUi();
        }

        private void CopyServerAddress()
        {
            CopyToClipboard(host.ServerAddress);
            ShowToast("已复制服务器地址", 1);
        }

        private void OpenProjectHome()
        {
            try { Process.Start("https://github.com/kunkundi/crossdesk"); } catch { }
        }

        // ---------------- Settings page actions (v2.2.0) ----------------

        private void SetSettingsTab(int t)
        {
            if (t < 0 || t > 4) return;
            if (settingsTab != t)
            {
                settingsTab = t;
                settingsScroll = 0;
                settingsMaxScroll = 0;
                UpdateTooltipReset();
                if (t == 4) FillServerInputs();
                LayoutInputs();
                Invalidate();
            }
        }

        private void FillServerInputs()
        {
            if (serverHostInput == null) return;
            SetFiltering(true);
            serverHostInput.Box.Text = settings.ServerHost ?? EngineHost.ServerArg;
            serverUpdateInput.Box.Text = settings.UpdateUrl ?? EngineHost.UpdateManifestUrl;
            serverCertInput.Box.Text = settings.CertPath ?? "";
            SetFiltering(false);
            serverLatencyMs = -1;
        }

        private void SyncAutoStartRegistry()
        {
            try
            {
                using (Microsoft.Win32.RegistryKey k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey("Software\\Microsoft\\Windows\\CurrentVersion\\Run", true))
                {
                    if (k == null) return;
                    if (settings.AutoStart) k.SetValue("CrossDeskUU", "\"" + Application.ExecutablePath + "\"");
                    else if (k.GetValue("CrossDeskUU") != null) k.DeleteValue("CrossDeskUU", false);
                }
            }
            catch { }
        }

        private void ApplyKeepAwake()
        {
            try
            {
                if (settings.KeepAwake) SetThreadExecutionState(0x80000003);
                else SetThreadExecutionState(0x80000000);
            }
            catch { }
        }

        private void ToggleAutoStart()
        {
            settings.AutoStart = !settings.AutoStart;
            settings.Save();
            SyncAutoStartRegistry();
            ShowToast(settings.AutoStart ? "已开启开机自动启动" : "已关闭开机自动启动", 1);
            Invalidate();
        }

        private void ToggleWakeOnLan()
        {
            settings.WakeOnLan = !settings.WakeOnLan;
            settings.Save();
            ShowToast(settings.WakeOnLan ? "已开启远程开机启动（需在路由器/BIOS 配合配置）" : "已关闭远程开机启动", 1);
            Invalidate();
        }

        private void ToggleKeepAwake()
        {
            settings.KeepAwake = !settings.KeepAwake;
            settings.Save();
            ApplyKeepAwake();
            ShowToast(settings.KeepAwake ? "已开启防止电脑休眠" : "已关闭防止电脑休眠", 1);
            Invalidate();
        }

        private void ToggleAutoUpdate()
        {
            settings.AutoUpdate = !settings.AutoUpdate;
            settings.Save();
            nextAutoUpdateCheck = settings.AutoUpdate ? DateTime.Now.AddSeconds(35) : DateTime.MaxValue;
            ShowToast(settings.AutoUpdate ? "已开启自动更新（闲时自动检测）" : "已关闭自动更新", 1);
            Invalidate();
        }

        private void ToggleDragFileFloat()
        {
            settings.DragFileFloat = !settings.DragFileFloat;
            settings.Save();
            ShowToast(settings.DragFileFloat ? "已开启被控时拖拽文件发送浮窗" : "已关闭被控时拖拽文件发送浮窗", 1);
            Invalidate();
        }

        private void ToggleClipboardDetect()
        {
            settings.ClipboardDetect = !settings.ClipboardDetect;
            settings.Save();
            ShowToast(settings.ClipboardDetect ? "已开启远程协助剪贴板识别" : "已关闭远程协助剪贴板识别", 1);
            Invalidate();
        }

        private void CycleCloseAction()
        {
            string cur = settings.CloseAction ?? "tray";
            string next = cur == "tray" ? "min" : cur == "min" ? "exit" : "tray";
            settings.CloseAction = next;
            settings.MinimizeToTray = next == "tray";
            settings.Save();
            ShowToast("关闭窗口时：" + CloseActionLabel(next), 1);
            Invalidate();
        }

        public static string CloseActionLabel(string v)
        {
            if (v == "tray") return "隐藏到系统托盘";
            if (v == "min") return "最小化到任务栏";
            return "直接退出程序";
        }

        private string BuildWakeInfo()
        {
            StringBuilder sb = new StringBuilder();
            try
            {
                NetworkInterface[] nis = NetworkInterface.GetAllNetworkInterfaces();
                for (int i = 0; i < nis.Length; i++)
                {
                    NetworkInterface ni = nis[i];
                    if (ni.NetworkInterfaceType == NetworkInterfaceType.Loopback || ni.NetworkInterfaceType == NetworkInterfaceType.Tunnel) continue;
                    if (ni.OperationalStatus != OperationalStatus.Up) continue;
                    PhysicalAddress pa = ni.GetPhysicalAddress();
                    byte[] bytes = pa != null ? pa.GetAddressBytes() : new byte[0];
                    string mac = bytes.Length == 0 ? "无物理地址" : BitConverter.ToString(bytes).Replace('-', ':');
                    sb.AppendLine(ni.Description);
                    sb.AppendLine("  MAC：" + mac);
                    try
                    {
                        foreach (UnicastIPAddressInformation ua in ni.GetIPProperties().UnicastAddresses)
                        {
                            if (ua.Address.AddressFamily == AddressFamily.InterNetwork)
                                sb.AppendLine("  IP：" + ua.Address.ToString());
                        }
                    }
                    catch { }
                    sb.AppendLine();
                }
            }
            catch { }
            if (sb.Length == 0) sb.AppendLine("暂未检测到可用的有线/无线网卡，请接入网络后重试。");
            return sb.ToString().TrimEnd();
        }

        private void OpenWakeHelp()
        {
            dialogMode = 5;
            LayoutInputs();
            Invalidate();
        }

        // ---- public server config ----
        private static bool ValidateServerArg(string raw, out string normalized, out string error)
        {
            normalized = "";
            error = "";
            string s = (raw ?? "").Trim();
            if (s.Length == 0) { error = "请填写信令服务器地址"; return false; }
            if (s.Equals("public", StringComparison.OrdinalIgnoreCase)) { normalized = "public"; return true; }
            if (s.StartsWith("http://", StringComparison.OrdinalIgnoreCase) || s.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
            { error = "信令服务器不要带 http:// 或 https:// 前缀"; return false; }
            if (s.IndexOf(' ') >= 0 || s.IndexOf('\t') >= 0) { error = "服务器地址不能包含空格"; return false; }
            int slash = s.IndexOf('/');
            string hp = slash >= 0 ? s.Substring(0, slash) : s;
            string path = slash >= 0 ? s.Substring(slash) : "";
            int colon = hp.LastIndexOf(':');
            if (colon <= 0 || colon >= hp.Length - 1) { error = "格式应为 主机:端口，例如 your-server.example.com:28080"; return false; }
            string h = hp.Substring(0, colon);
            string p = hp.Substring(colon + 1);
            int port;
            if (h.Length == 0 || h.IndexOf(':') >= 0) { error = "主机地址格式不正确（暂不支持 IPv6）"; return false; }
            if (!int.TryParse(p, out port) || port < 1 || port > 65535) { error = "端口必须是 1-65535 的数字"; return false; }
            if (path.Length > 0 && path.IndexOf(' ') >= 0) { error = "路径部分不能包含空格"; return false; }
            normalized = hp + path;
            return true;
        }

        private void OpenServerHelp()
        {
            dialogMode = 4;
            LayoutInputs();
            Invalidate();
        }

        private void BrowseCertFile()
        {
            using (OpenFileDialog ofd = new OpenFileDialog())
            {
                ofd.Title = "选择服务端根证书";
                ofd.Filter = "证书文件 (*.cer;*.crt;*.pem)|*.cer;*.crt;*.pem|所有文件 (*.*)|*.*";
                string cur = serverCertInput.Box.Text.Trim();
                if (cur.Length > 0 && File.Exists(cur)) ofd.InitialDirectory = Path.GetDirectoryName(cur);
                if (ofd.ShowDialog(this) == DialogResult.OK)
                {
                    SetFiltering(true);
                    serverCertInput.Box.Text = ofd.FileName;
                    SetFiltering(false);
                    UpdateHint(serverCertInput);
                    Invalidate();
                }
            }
        }

        private void SavePublicServerConfig()
        {
            string rawHost = serverHostInput.Box.Text;
            string normalized, err;
            if (!ValidateServerArg(rawHost, out normalized, out err))
            {
                ShowToast(err, 2);
                return;
            }
            string uurl = serverUpdateInput.Box.Text.Trim();
            Uri uri;
            if (!Uri.TryCreate(uurl, UriKind.Absolute, out uri) || (uri.Scheme != "http" && uri.Scheme != "https"))
            {
                ShowToast("更新地址需为 http:// 或 https:// 开头的完整 latest.json 地址", 2);
                return;
            }
            string cert = serverCertInput.Box.Text.Trim();
            if (cert.Length > 0 && !File.Exists(cert))
            {
                ShowToast("根证书文件不存在，请重新选择或留空使用内置证书", 2);
                return;
            }
            settings.ServerHost = normalized;
            settings.UpdateUrl = uurl;
            settings.CertPath = cert;
            settings.Save();
            serverLatencyMs = -1;
            ShowToast("公网服务端配置已保存，正在重启远程引擎应用…", 1);
            if (host != null) host.RequestRestart();
            Invalidate();
        }

        private void ResetServerDefaults()
        {
            SetFiltering(true);
            serverHostInput.Box.Text = EngineHost.ServerArg;
            serverUpdateInput.Box.Text = EngineHost.UpdateManifestUrl;
            serverCertInput.Box.Text = "";
            SetFiltering(false);
            settings.TurnMode = "auto";
            UpdateHint(serverHostInput);
            UpdateHint(serverUpdateInput);
            UpdateHint(serverCertInput);
            ShowToast("已填入默认配置，点击“保存并应用”后生效", 1);
            Invalidate();
        }

        private void TestServerConnectivity()
        {
            if (testingServer) return;
            string raw = page == 4 && settingsTab == 4 ? serverHostInput.Box.Text : settings.ServerHost;
            string normalized, err;
            if (!ValidateServerArg(raw, out normalized, out err))
            {
                ShowToast(err, 2);
                return;
            }
            if (normalized == "public") { ShowToast("公共服务器由 CrossDesk 官方托管，无需测试；如需测试请填写自建服务器地址", 0); return; }
            int slash = normalized.IndexOf('/');
            string hp = slash >= 0 ? normalized.Substring(0, slash) : normalized;
            int colon = hp.LastIndexOf(':');
            string th = hp.Substring(0, colon);
            int tp = int.Parse(hp.Substring(colon + 1));
            testingServer = true;
            ShowToast("正在测试 " + th + ":" + tp + " 连通性…", 0);
            Invalidate();
            Thread t = new Thread(delegate()
            {
                int ms = -1;
                string error = "";
                try
                {
                    using (TcpClient tc = new TcpClient())
                    {
                        Stopwatch sw = Stopwatch.StartNew();
                        IAsyncResult ar = tc.BeginConnect(th, tp, null, null);
                        if (!ar.AsyncWaitHandle.WaitOne(4000))
                        {
                            error = "连接超时";
                        }
                        else
                        {
                            tc.EndConnect(ar);
                            ms = (int)sw.ElapsedMilliseconds;
                        }
                    }
                }
                catch (Exception ex)
                {
                    error = ex.Message;
                    if (error.Length > 26) error = error.Substring(0, 26) + "…";
                }
                PostToUi(delegate
                {
                    testingServer = false;
                    serverLatencyMs = ms;
                    if (ms >= 0) ShowToast("服务器连通正常 · 延迟 " + ms + " ms", 1);
                    else ShowToast("无法连接服务器：" + (error.Length > 0 ? error : "未知错误"), 2);
                    Invalidate();
                });
            });
            t.IsBackground = true;
            t.Start();
        }

        // ---- file transfer / proxy path ----
        private void ChooseTransferFolder()
        {
            using (FolderBrowserDialog fbd = new FolderBrowserDialog())
            {
                fbd.Description = "选择移动设备传输文件存储路径";
                fbd.SelectedPath = settings.TransferPath;
                if (fbd.ShowDialog(this) == DialogResult.OK)
                {
                    settings.TransferPath = fbd.SelectedPath;
                    settings.Save();
                    ShowToast("已更新文件存储路径", 1);
                    Invalidate();
                }
            }
        }

        private void OpenPathEdit(string mode)
        {
            proxyEditMode = mode;
            dialogMode = 6;
            dialogError = "";
            SetFiltering(true);
            pathBox.Box.Text = mode == "transfer" ? settings.TransferPath : settings.ProxyUrl;
            SetFiltering(false);
            UpdateHint(pathBox);
            LayoutInputs();
            pathBox.Box.Focus();
            pathBox.Box.SelectAll();
            Invalidate();
        }

        private void SavePathDialog()
        {
            string v = pathBox.Box.Text.Trim();
            if (proxyEditMode == "transfer")
            {
                if (v.Length == 0) { dialogError = "请输入文件存储路径"; Invalidate(); return; }
                settings.TransferPath = v;
                ShowToast("文件存储路径已保存", 1);
            }
            else
            {
                settings.ProxyUrl = v;
                ShowToast("代理地址已保存", 1);
            }
            settings.Save();
            CloseDialog();
            Invalidate();
        }

        // ---- security / network toggles ----
        private void ToggleSecurityPref(int which)
        {
            if (which == 0) settings.PrivacyScreen = !settings.PrivacyScreen;
            else if (which == 1) settings.PrivacyBlack = !settings.PrivacyBlack;
            else if (which == 2) settings.PrivacyLocalUnlock = !settings.PrivacyLocalUnlock;
            else if (which == 3) settings.LockOnDisconnect = !settings.LockOnDisconnect;
            else if (which == 4) settings.TrustedOnly = !settings.TrustedOnly;
            else if (which == 5) settings.EnableSrtp = !settings.EnableSrtp;
            else if (which == 6) settings.MuteLocalAudio = !settings.MuteLocalAudio;
            settings.Save();
            ShowToast("安全设置已保存，重启远程引擎后生效", 1);
            Invalidate();
        }

        private void ToggleNetworkPref(int which)
        {
            if (which == 0) settings.TurnEnabled = !settings.TurnEnabled;
            else if (which == 1) settings.IpDirect = !settings.IpDirect;
            else if (which == 2) settings.IpDirectOnly = !settings.IpDirectOnly;
            else if (which == 3) settings.RealtimeRate = !settings.RealtimeRate;
            settings.Save();
            ShowToast("网络设置已保存，重启远程引擎后生效", 1);
            Invalidate();
        }

        private void CycleTurnMode()
        {
            string[] modes = new string[] { "auto", "udp", "tcp", "relay", "off" };
            string[] labels = new string[] { "自动（推荐）", "仅 UDP", "仅 TCP", "仅中继", "关闭 TURN" };
            int idx = Array.IndexOf(modes, settings.TurnMode);
            idx = (idx + 1) % modes.Length;
            settings.TurnMode = modes[idx];
            settings.Save();
            ShowToast("TURN 模式：" + labels[idx] + "（保存成功，重启引擎后生效）", 1);
            Invalidate();
        }

        private void CycleProxyMode()
        {
            settings.ProxyMode = (settings.ProxyMode + 1) % 4;
            settings.Save();
            ShowToast("代理模式：" + ProxyModeLabel(settings.ProxyMode) + "（重启引擎后生效）", 1);
            Invalidate();
        }

        public static string ProxyModeLabel(int mode)
        {
            if (mode == 1) return "使用系统代理";
            if (mode == 2) return "HTTP 代理";
            if (mode == 3) return "SOCKS5 代理";
            return "不使用代理";
        }

        public static string TurnModeLabel(string mode)
        {
            if (mode == "udp") return "仅 UDP";
            if (mode == "tcp") return "仅 TCP";
            if (mode == "relay") return "仅中继";
            if (mode == "off") return "关闭 TURN";
            return "自动（推荐）";
        }

        private void RestartEngineNow()
        {
            if (host == null) return;
            if (!settings.AutoAssist)
            {
                settings.AutoAssist = true;
                settings.Save();
                host.SetAssist(true);
            }
            host.RequestRestart();
            ShowToast("正在重启远程引擎并应用配置…", 0);
            Invalidate();
        }

        // ---- shortcuts & macOS mappings ----
        private void OpenShortcutDialog(string id)
        {
            if (!ShortcutCatalog.Contains(id)) return;
            shortcutEditId = id;
            shortcutCaptureCombo = settings.Shortcuts.ContainsKey(id) ? (settings.Shortcuts[id] ?? "") : ShortcutCatalog.DefaultFor(id);
            shortcutCaptureError = "";
            dialogMode = 3;
            LayoutInputs();
            Focus();
            Invalidate();
        }

        private void SaveShortcutDialog()
        {
            string combo = (shortcutCaptureCombo ?? "").Trim();
            if (combo.Length > 0)
            {
                for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
                {
                    ShortcutItem it = ShortcutCatalog.Items[i];
                    if (it.Id == shortcutEditId) continue;
                    string cv = settings.Shortcuts.ContainsKey(it.Id) ? (settings.Shortcuts[it.Id] ?? "") : "";
                    if (cv.Length > 0 && string.Equals(cv, combo, StringComparison.OrdinalIgnoreCase))
                    {
                        shortcutCaptureError = "该快捷键已被「" + it.Label + "」占用";
                        Invalidate();
                        return;
                    }
                }
            }
            settings.Shortcuts[shortcutEditId] = combo;
            settings.Save();
            CloseDialog();
            RegisterAllHotKeys();
            ShowToast(combo.Length == 0 ? "已清除该快捷键" : "快捷键已保存", 1);
            Invalidate();
        }

        private void ClearShortcutDialog()
        {
            shortcutCaptureCombo = "";
            shortcutCaptureError = "";
            SaveShortcutDialog();
        }

        private void ResetShortcutDefaults()
        {
            settings.Shortcuts.Clear();
            for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
                settings.Shortcuts[ShortcutCatalog.Items[i].Id] = ShortcutCatalog.Items[i].DefaultKey;
            settings.Save();
            RegisterAllHotKeys();
            ShowToast("已还原全部默认快捷键", 1);
            Invalidate();
        }

        private void ResetMacMappingDefaults()
        {
            settings.MacWin = "Command";
            settings.MacAlt = "Option";
            settings.MacCtrl = "Control";
            settings.Save();
            ShowToast("已还原 macOS 按键映射默认值", 1);
            Invalidate();
        }

        private void CycleMacMapping(int which)
        {
            string[] vals = new string[] { "Command", "Option", "Control", "None" };
            string[] labels = new string[] { "Command ⌘", "Option ⌥", "Control ⌃", "不映射" };
            string cur = which == 0 ? settings.MacWin : which == 1 ? settings.MacAlt : settings.MacCtrl;
            int idx = Array.IndexOf(vals, cur);
            idx = (idx + 1) % vals.Length;
            if (which == 0) settings.MacWin = vals[idx];
            else if (which == 1) settings.MacAlt = vals[idx];
            else settings.MacCtrl = vals[idx];
            settings.Save();
            string keyName = which == 0 ? "Win 键" : which == 1 ? "Alt 键" : "Ctrl 键";
            ShowToast(keyName + " 映射为 " + labels[idx] + "（保存成功）", 1);
            Invalidate();
        }

        public static string MacMapLabel(string v)
        {
            if (v == "Command") return "Command ⌘";
            if (v == "Option") return "Option ⌥";
            if (v == "Control") return "Control ⌃";
            return "不映射";
        }

        private static bool IsModifierKey(Keys k)
        {
            return k == Keys.ControlKey || k == Keys.LControlKey || k == Keys.RControlKey ||
                   k == Keys.ShiftKey || k == Keys.LShiftKey || k == Keys.RShiftKey ||
                   k == Keys.Menu || k == Keys.LMenu || k == Keys.RMenu ||
                   k == Keys.LWin || k == Keys.RWin;
        }

        private static string ShortcutKeyToken(int vk)
        {
            if (vk >= 65 && vk <= 90) return ((char)vk).ToString();
            if (vk >= 48 && vk <= 57) return ((char)vk).ToString();
            if (vk >= 112 && vk <= 123) return "F" + (vk - 111);
            switch (vk)
            {
                case 37: return "Left";
                case 38: return "Up";
                case 39: return "Right";
                case 40: return "Down";
                case 13: return "Enter";
                case 9: return "Tab";
                case 32: return "Space";
                case 220: return "\\";
                case 191: return "/";
                case 189: return "-";
                case 187: return "=";
                case 219: return "[";
                case 221: return "]";
                case 186: return ";";
                case 222: return "'";
                case 192: return "`";
                case 188: return ",";
                case 190: return ".";
            }
            return "";
        }

        private static string BuildComboFromEvent(bool ctrl, bool alt, bool shift, int vk)
        {
            string kt = ShortcutKeyToken(vk);
            if (kt.Length == 0) return "";
            bool isF = vk >= 112 && vk <= 123;
            if (!ctrl && !alt && !shift && !isF) return "";
            List<string> parts = new List<string>();
            if (ctrl) parts.Add("Ctrl");
            if (alt) parts.Add("Alt");
            if (shift) parts.Add("Shift");
            parts.Add(kt);
            return string.Join("+", parts.ToArray());
        }

        private static bool ParseShortcutCombo(string combo, out uint mods, out uint vk)
        {
            mods = 0; vk = 0;
            if (string.IsNullOrEmpty(combo)) return false;
            string[] parts = combo.Split('+');
            if (parts.Length == 0) return false;
            for (int i = 0; i < parts.Length - 1; i++)
            {
                string p = parts[i];
                if (p == "Ctrl") mods |= 0x0002;
                else if (p == "Alt") mods |= 0x0001;
                else if (p == "Shift") mods |= 0x0004;
                else if (p == "Win") mods |= 0x0008;
                else return false;
            }
            string k = parts[parts.Length - 1];
            if (k.Length == 1)
            {
                char c = k[0];
                if (c >= 'A' && c <= 'Z') { vk = (uint)c; return true; }
                if (c >= '0' && c <= '9') { vk = (uint)c; return true; }
                if (c == '\\') { vk = 0xDC; return true; }
                if (c == '/') { vk = 0xBF; return true; }
                if (c == '-') { vk = 0xBD; return true; }
                if (c == '=') { vk = 0xBB; return true; }
                if (c == '[') { vk = 0xDB; return true; }
                if (c == ']') { vk = 0xDD; return true; }
                if (c == ';') { vk = 0xBA; return true; }
                if (c == '\'') { vk = 0xDE; return true; }
                if (c == '`') { vk = 0xC0; return true; }
                if (c == ',') { vk = 0xBC; return true; }
                if (c == '.') { vk = 0xBE; return true; }
                return false;
            }
            switch (k)
            {
                case "Left": vk = 0x25; return true;
                case "Up": vk = 0x26; return true;
                case "Right": vk = 0x27; return true;
                case "Down": vk = 0x28; return true;
                case "Enter": vk = 0x0D; return true;
                case "Tab": vk = 0x09; return true;
                case "Space": vk = 0x20; return true;
            }
            if (k.Length >= 2 && k[0] == 'F')
            {
                int n;
                if (int.TryParse(k.Substring(1), out n) && n >= 1 && n <= 12) { vk = (uint)(0x70 + n - 1); return true; }
            }
            return false;
        }

        private void UnregisterAllHotKeys()
        {
            hotkeyMap.Clear();
            if (keyboardHook != IntPtr.Zero)
            {
                try { UnhookWindowsHookEx(keyboardHook); } catch { }
                keyboardHook = IntPtr.Zero;
            }
        }

        private bool IsHotkeyContextActive()
        {
            if (dialogMode == 3) return false;
            try
            {
                if (GetRemoteWindows().Count > 0) return true;
                IntPtr fg = GetForegroundWindow();
                uint pid = 0;
                GetWindowThreadProcessId(fg, out pid);
                return pid == (uint)Process.GetCurrentProcess().Id;
            }
            catch { return false; }
        }

        private IntPtr KeyboardHookCallback(int nCode, IntPtr wParam, IntPtr lParam)
        {
            try
            {
                int msg = wParam.ToInt32();
                bool down = msg == 0x0100 || msg == 0x0104;
                if (nCode >= 0 && down && IsHotkeyContextActive())
                {
                    KBDLLHOOKSTRUCT ks = (KBDLLHOOKSTRUCT)Marshal.PtrToStructure(lParam, typeof(KBDLLHOOKSTRUCT));
                    uint mods = 0;
                    if ((GetAsyncKeyState(0x11) & 0x8000) != 0) mods |= 0x0002;
                    if ((GetAsyncKeyState(0x12) & 0x8000) != 0) mods |= 0x0001;
                    if ((GetAsyncKeyState(0x10) & 0x8000) != 0) mods |= 0x0004;
                    uint mapKey = (mods << 16) | (ks.vkCode & 0xFFFF);
                    string actionId;
                    if (hotkeyMap.TryGetValue(mapKey, out actionId))
                    {
                        PostToUi(delegate { try { ExecuteShortcut(actionId); } catch { } });
                        return (IntPtr)1;
                    }
                }
            }
            catch { }
            return CallNextHookEx(keyboardHook, nCode, wParam, lParam);
        }

        private void RegisterAllHotKeys()
        {
            UnregisterAllHotKeys();
            for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
            {
                ShortcutItem it = ShortcutCatalog.Items[i];
                string combo = settings.Shortcuts.ContainsKey(it.Id) ? (settings.Shortcuts[it.Id] ?? "") : "";
                if (combo.Length == 0) continue;
                uint mods, vk;
                if (!ParseShortcutCombo(combo, out mods, out vk)) continue;
                bool isF = vk >= 0x70 && vk <= 0x7B;
                if (mods == 0 && !isF) continue;
                uint mapKey = (mods << 16) | (vk & 0xFFFF);
                if (!hotkeyMap.ContainsKey(mapKey)) hotkeyMap[mapKey] = it.Id;
            }
            if (hotkeyMap.Count == 0) return;
            try
            {
                keyboardHookProc = KeyboardHookCallback;
                keyboardHook = SetWindowsHookEx(13, keyboardHookProc, GetModuleHandle(null), 0);
            }
            catch
            {
                keyboardHook = IntPtr.Zero;
            }
        }

        private void NotifyBalloon(string title, string text)
        {
            try
            {
                if (trayIcon != null && Visible == false)
                {
                    trayIcon.ShowBalloonTip(2600, title, text, ToolTipIcon.Info);
                    return;
                }
            }
            catch { }
            ShowToast(text, 1);
        }

        private void ExecuteShortcut(string actionId)
        {
            string label = ShortcutCatalog.LabelFor(actionId);
            List<IntPtr> remotes = GetRemoteWindows();
            IntPtr remote = remotes.Count > 0 ? remotes[0] : IntPtr.Zero;
            if (actionId == "fullscreen")
            {
                if (remote == IntPtr.Zero) { NotifyBalloon("快捷操作", "当前没有进行中的远程会话"); return; }
                if (IsZoomed(remote)) ShowWindow(remote, 9);
                else ShowWindow(remote, 3);
                SetForegroundWindow(remote);
                return;
            }
            if (actionId == "mini_window")
            {
                if (remote == IntPtr.Zero) { NotifyBalloon("快捷操作", "当前没有进行中的远程会话"); return; }
                RECT rr;
                GetWindowRect(remote, out rr);
                int cw = rr.Right - rr.Left, ch = rr.Bottom - rr.Top;
                if (cw <= 620)
                {
                    Screen scr = Screen.PrimaryScreen;
                    int nw = Math.Min(1100, scr.WorkingArea.Width - 120);
                    int nh = Math.Min(700, scr.WorkingArea.Height - 100);
                    SetWindowPos(remote, IntPtr.Zero, scr.WorkingArea.X + (scr.WorkingArea.Width - nw) / 2, scr.WorkingArea.Y + (scr.WorkingArea.Height - nh) / 2, nw, nh, 0x0004);
                }
                else
                {
                    Screen scr = Screen.PrimaryScreen;
                    SetWindowPos(remote, IntPtr.Zero, scr.WorkingArea.Right - 520, scr.WorkingArea.Bottom - 360, 480, 320, 0x0004);
                }
                SetForegroundWindow(remote);
                return;
            }
            if (actionId == "exit_remote")
            {
                if (remotes.Count == 0) { NotifyBalloon("快捷操作", "当前没有进行中的远程会话"); return; }
                for (int i = 0; i < remotes.Count; i++) PostMessage(remotes[i], 0x0010, IntPtr.Zero, IntPtr.Zero);
                return;
            }
            if (actionId == "boss_key")
            {
                bool anyVisible = false;
                for (int i = 0; i < remotes.Count; i++) if (IsWindowVisible(remotes[i])) anyVisible = true;
                if (anyVisible || Visible)
                {
                    for (int i = 0; i < remotes.Count; i++) ShowWindow(remotes[i], 0);
                    if (Visible) HideToTray();
                }
                else
                {
                    RestoreFromTray();
                    for (int i = 0; i < remotes.Count; i++) { ShowWindow(remotes[i], 5); SetForegroundWindow(remotes[i]); }
                }
                return;
            }
            if (actionId == "mute")
            {
                keybd_event(0xAD, 0, 0, UIntPtr.Zero);
                keybd_event(0xAD, 0, 2, UIntPtr.Zero);
                NotifyBalloon("快捷操作", "已切换本机静音状态");
                return;
            }
            if (actionId == "switch_window")
            {
                if (remotes.Count == 0) { NotifyBalloon("快捷操作", "当前没有进行中的远程会话"); return; }
                IntPtr fg = GetForegroundWindow();
                int cur = remotes.IndexOf(fg);
                IntPtr next = remotes[(cur + 1) % remotes.Count];
                ShowWindow(next, 5);
                SetForegroundWindow(next);
                return;
            }
            if (actionId == "net_status")
            {
                NotifyBalloon("网络状态", "引擎：" + engineState + " · 服务器：" + host.ServerAddress + (serverLatencyMs >= 0 ? " · 延迟 " + serverLatencyMs + " ms" : ""));
                return;
            }
            if (actionId == "file_transfer")
            {
                try
                {
                    string dir = string.IsNullOrEmpty(settings.TransferPath) ? AppSettings.DefaultTransferPath : settings.TransferPath;
                    Directory.CreateDirectory(dir);
                    Process.Start("explorer.exe", dir);
                    NotifyBalloon("文件传输", "已打开文件接收目录：" + dir);
                }
                catch { NotifyBalloon("文件传输", "无法打开存储目录，请在设置中检查路径"); }
                return;
            }
            if (actionId == "privacy_screen")
            {
                settings.PrivacyScreen = !settings.PrivacyScreen;
                settings.Save();
                NotifyBalloon("隐私屏保", settings.PrivacyScreen ? "已开启（重启远程引擎后生效）" : "已关闭（重启远程引擎后生效）");
                Invalidate();
                return;
            }
            NotifyBalloon("快捷操作", "已触发「" + label + "」，请在远程会话窗口顶部工具栏中操作对应功能");
        }

        private void BeginRemoteTitleSync(string peer)
        {
            if (!Regex.IsMatch(peer ?? "", "^[0-9]{9}$")) return;
            pendingRemotePeer = peer;
            pendingRemoteWindowSince = Environment.TickCount;
            pendingRemoteWindowUntil = unchecked(Environment.TickCount + 30000);
            lastRemoteTitleSyncTick = 0;
            SyncRemoteWindowTitles();
        }

        private static string GetWindowTitleText(IntPtr h)
        {
            StringBuilder sb = new StringBuilder(512);
            try { GetWindowText(h, sb, sb.Capacity); } catch { }
            return sb.ToString();
        }

        private static string ExtractDeviceIdFromTitle(string title)
        {
            if (string.IsNullOrEmpty(title)) return "";
            Match m = Regex.Match(title, "\\(([0-9][0-9 ]{7,13}[0-9])\\)");
            if (!m.Success) m = Regex.Match(title, "(?<![0-9])([0-9][0-9 ]{7,13}[0-9])(?![0-9])");
            if (!m.Success) return "";
            string digits = Regex.Replace(m.Groups[1].Value, "[^0-9]", "");
            return digits.Length == 9 ? digits : "";
        }

        private string BuildRemoteWindowTitle(string peerId)
        {
            string name = DeviceDisplayName(peerId);
            if (string.IsNullOrEmpty(name)) return "";
            return name;
        }

        private void SyncRemoteWindowTitles()
        {
            int now = Environment.TickCount;
            if (lastRemoteTitleSyncTick != 0 && unchecked(now - lastRemoteTitleSyncTick) < 400) return;
            lastRemoteTitleSyncTick = now;
            List<IntPtr> wins = GetRemoteWindows();
            if (wins.Count == 0)
            {
                if (remoteWindowPeers.Count > 0) remoteWindowPeers.Clear();
                if (pendingRemotePeer.Length > 0 && unchecked(now - pendingRemoteWindowUntil) > 0) pendingRemotePeer = "";
                return;
            }
            List<IntPtr> dead = new List<IntPtr>();
            foreach (IntPtr k in remoteWindowPeers.Keys)
            {
                if (!wins.Contains(k)) dead.Add(k);
            }
            for (int i = 0; i < dead.Count; i++) remoteWindowPeers.Remove(dead[i]);

            bool hasPending = Regex.IsMatch(pendingRemotePeer ?? "", "^[0-9]{9}$");
            bool pendingMatched = !hasPending;
            for (int i = 0; i < wins.Count; i++)
            {
                IntPtr h = wins[i];
                string cur = GetWindowTitleText(h);
                string peer = "";
                bool mapped = remoteWindowPeers.TryGetValue(h, out peer);
                if (!mapped || !Regex.IsMatch(peer ?? "", "^[0-9]{9}$"))
                {
                    if (hasPending && !pendingRemoteExistingWindows.Contains(h))
                    {
                        peer = pendingRemotePeer;
                        pendingMatched = true;
                    }
                    else
                    {
                        string parsed = ExtractDeviceIdFromTitle(cur);
                        peer = Regex.IsMatch(parsed, "^[0-9]{9}$") ? parsed : "";
                        if (hasPending && peer == pendingRemotePeer) pendingMatched = true;
                    }
                    if (Regex.IsMatch(peer, "^[0-9]{9}$")) remoteWindowPeers[h] = peer;
                }
                if (!Regex.IsMatch(peer ?? "", "^[0-9]{9}$")) continue;
                string desired = BuildRemoteWindowTitle(peer);
                if (desired.Length == 0 || string.Equals(cur, desired, StringComparison.Ordinal)) continue;
                bool tracked = remoteWindowPeers.ContainsKey(h);
                if (!tracked && !cur.StartsWith("CrossDesk — ", StringComparison.Ordinal) && !cur.StartsWith("CrossDesk - ", StringComparison.Ordinal)) continue;
                try { SetWindowText(h, desired); } catch { }
            }
            if (hasPending && !pendingMatched && unchecked(now - pendingRemoteWindowSince) > 2500)
            {
                IntPtr fg = GetForegroundWindow();
                if (fg != IntPtr.Zero && wins.Contains(fg) && !remoteWindowPeers.ContainsKey(fg))
                {
                    remoteWindowPeers[fg] = pendingRemotePeer;
                    pendingMatched = true;
                    string curFg = GetWindowTitleText(fg);
                    string desiredFg = BuildRemoteWindowTitle(pendingRemotePeer);
                    if (desiredFg.Length > 0 && !string.Equals(curFg, desiredFg, StringComparison.Ordinal))
                    {
                        try { SetWindowText(fg, desiredFg); } catch { }
                    }
                }
            }
            if (pendingMatched || unchecked(now - pendingRemoteWindowUntil) > 0) pendingRemotePeer = "";
        }

        private List<IntPtr> GetRemoteWindows()
        {
            List<IntPtr> list = new List<IntPtr>();
            EnumWindows(delegate(IntPtr h, IntPtr l)
            {
                try
                {
                    StringBuilder sb = new StringBuilder(256);
                    GetWindowText(h, sb, 256);
                    string t = sb.ToString();
                    bool tracked = remoteWindowPeers.ContainsKey(h);
                    if (!tracked && !t.StartsWith("CrossDesk — ", StringComparison.Ordinal) && !t.StartsWith("CrossDesk - ", StringComparison.Ordinal)) return true;
                    StringBuilder cb = new StringBuilder(128);
                    GetClassName(h, cb, 128);
                    if (!cb.ToString().StartsWith("Window Class", StringComparison.Ordinal)) return true;
                    uint pid = 0;
                    GetWindowThreadProcessId(h, out pid);
                    if (pid == 0) return true;
                    string pn = "";
                    try { pn = Process.GetProcessById((int)pid).ProcessName; } catch { }
                    if (!string.Equals(pn, "CrossDesk", StringComparison.OrdinalIgnoreCase)) return true;
                    list.Add(h);
                }
                catch { }
                return true;
            }, IntPtr.Zero);
            return list;
        }

        // ---------------- One-click client update ----------------

        private void StartOneClickUpdate()
        {
            StartOneClickUpdateInternal(false);
        }

        private void StartOneClickUpdateInternal(bool silent)
        {
            if (updateState == "checking" || updateState == "downloading" || updateState == "applying") return;
            updateSilent = silent;
            updateState = "checking";
            updateMessage = silent ? "" : "正在检查更新…";
            if (!silent) ShowToast("正在检查客户端更新…", 0);
            Invalidate();
            Thread t = new Thread(delegate() { UpdateWorker(silent); });
            t.IsBackground = true;
            t.Start();
        }

        private void SetUpdateState(string state, string message, string toast, int toastKind)
        {
            PostToUi(delegate
            {
                updateState = state;
                updateMessage = message;
                if (toast != null) ShowToast(toast, toastKind);
                Invalidate();
            });
        }

        private void UpdateWorker(bool silent)
        {
            try
            {
                string baseUrl = host.CurrentUpdateManifestUrl;
                string manifestUrl = baseUrl + (baseUrl.IndexOf('?') >= 0 ? "&" : "?") + "t=" + DateTime.UtcNow.Ticks;
                string json = HttpGetText(manifestUrl);
                string version = JsonValue(json, "version");
                string url = JsonValue(json, "url");
                string sha = JsonValue(json, "sha256");
                string notes = JsonValue(json, "notes");
                if (version.Length == 0 || url.Length == 0)
                {
                    if (silent) SetUpdateState("idle", "", null, 0);
                    else SetUpdateState("error", "更新清单格式不正确", "更新失败：清单格式不正确", 2);
                    return;
                }
                if (CompareVersions(version, EngineHost.ClientVersion) <= 0)
                {
                    SetUpdateState("latest", "当前已是最新版本 v" + EngineHost.ClientVersion, silent ? null : "当前已是最新版本", 1);
                    return;
                }
                SetUpdateState("downloading", "发现 v" + version + "，正在下载安装包…", silent ? null : "发现新版本 v" + version + "，开始下载", 0);
                string fileName = "CrossDeskUU-update-" + version + ".exe";
                string tempExe = Path.Combine(Path.GetTempPath(), fileName);
                if (File.Exists(tempExe)) { try { File.Delete(tempExe); } catch { } }
                HttpDownloadFile(url, tempExe);
                if (sha.Length > 0)
                {
                    string actual = Sha256File(tempExe);
                    if (!string.Equals(actual, sha, StringComparison.OrdinalIgnoreCase))
                    {
                        try { File.Delete(tempExe); } catch { }
                        SetUpdateState("error", "安装包校验失败", "更新失败：安装包校验不一致", 2);
                        return;
                    }
                }
                SetUpdateState("applying", "下载完成，正在重启并安装更新…", silent ? null : "下载完成，即将重启并更新到 v" + version, 0);
                Thread.Sleep(550);
                string current = Process.GetCurrentProcess().MainModule.FileName;
                string args = "--apply-update \"" + current + "\" " + Process.GetCurrentProcess().Id;
                ProcessStartInfo psi = new ProcessStartInfo(tempExe, args);
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                Process.Start(psi);
                Thread.Sleep(350);
                PostToUi(delegate { exiting = true; Close(); });
            }
            catch (Exception ex)
            {
                if (silent) { SetUpdateState("idle", "", null, 0); return; }
                string msg = ex.Message;
                if (msg.Length > 20) msg = msg.Substring(0, 20) + "…";
                SetUpdateState("error", "检查更新失败：" + msg, "更新失败：" + msg, 2);
            }
        }

        private static string HttpGetText(string url)
        {
            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Proxy = null;
            req.Timeout = 12000;
            req.ReadWriteTimeout = 15000;
            req.CachePolicy = new System.Net.Cache.RequestCachePolicy(System.Net.Cache.RequestCacheLevel.NoCacheNoStore);
            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
            using (StreamReader sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
                return sr.ReadToEnd();
        }

        private static void HttpDownloadFile(string url, string dest)
        {
            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Proxy = null;
            req.Timeout = 15000;
            req.ReadWriteTimeout = 30000;
            req.CachePolicy = new System.Net.Cache.RequestCachePolicy(System.Net.Cache.RequestCacheLevel.NoCacheNoStore);
            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
            using (Stream src = resp.GetResponseStream())
            using (FileStream fs = new FileStream(dest, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                byte[] buf = new byte[65536];
                int n;
                while ((n = src.Read(buf, 0, buf.Length)) > 0) fs.Write(buf, 0, n);
            }
        }

        private static string Sha256File(string path)
        {
            using (FileStream fs = File.OpenRead(path))
            using (SHA256 sha = SHA256.Create())
            {
                byte[] hash = sha.ComputeHash(fs);
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < hash.Length; i++) sb.Append(hash[i].ToString("x2"));
                return sb.ToString();
            }
        }

        private static string JsonValue(string json, string key)
        {
            if (json == null) return "";
            Match m = Regex.Match(json, "\"" + Regex.Escape(key) + "\"\\s*:\\s*\"([^\"]*)\"");
            if (m.Success) return m.Groups[1].Value.Replace("\\/", "/").Replace("\\\"", "\"");
            return "";
        }

        private static bool JsonBool(string json, string key)
        {
            if (json == null) return false;
            return Regex.IsMatch(json, "\"" + Regex.Escape(key) + "\"\\s*:\\s*true", RegexOptions.IgnoreCase);
        }

        private static long JsonLong(string json, string key)
        {
            if (json == null) return 0;
            Match m = Regex.Match(json, "\"" + Regex.Escape(key) + "\"\\s*:\\s*(-?[0-9]+)");
            long v = 0;
            if (m.Success) long.TryParse(m.Groups[1].Value, out v);
            return v;
        }

        private static int CompareVersions(string a, string b)
        {
            try
            {
                string[] pa = (a ?? "0").TrimStart('v', 'V').Split('.');
                string[] pb = (b ?? "0").TrimStart('v', 'V').Split('.');
                int n = Math.Max(pa.Length, pb.Length);
                for (int i = 0; i < n; i++)
                {
                    int va = 0, vb = 0;
                    if (i < pa.Length) int.TryParse(pa[i], out va);
                    if (i < pb.Length) int.TryParse(pb[i], out vb);
                    if (va != vb) return va > vb ? 1 : -1;
                }
                return 0;
            }
            catch { return 0; }
        }

        // ---------------- Tray / window chrome ----------------

        private void SetupTray()
        {
            trayIcon = new NotifyIcon();
            try { trayIcon.Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }
            trayIcon.Text = "CrossDesk 远程";
            ContextMenuStrip menu = new ContextMenuStrip();
            ToolStripMenuItem showItem = new ToolStripMenuItem("显示 UU 主界面");
            showItem.Click += delegate { RestoreFromTray(); };
            ToolStripMenuItem exitItem = new ToolStripMenuItem("退出");
            exitItem.Click += delegate { exiting = true; Close(); };
            menu.Items.Add(showItem);
            menu.Items.Add(new ToolStripSeparator());
            menu.Items.Add(exitItem);
            trayIcon.ContextMenuStrip = menu;
            trayIcon.DoubleClick += delegate { RestoreFromTray(); };
            trayIcon.Visible = true;
        }

        private void HideToTray()
        {
            Hide();
            ShowInTaskbar = false;
            if (!trayTipShown)
            {
                trayTipShown = true;
                try { trayIcon.ShowBalloonTip(1600, "CrossDesk 远程", "程序已最小化到托盘，双击图标可恢复。", ToolTipIcon.Info); } catch { }
            }
        }

        private void RestoreFromTray()
        {
            if (defaultUiMode)
            {
                SwitchToUuUi();
                return;
            }
            Show();
            ShowInTaskbar = true;
            if (WindowState == FormWindowState.Minimized) WindowState = FormWindowState.Normal;
            Activate();
            SetForegroundWindow(Handle);
            Invalidate();
        }

        private void HandleCloseRequest()
        {
            string act = settings.CloseAction ?? "exit";
            if (act == "tray")
            {
                HideToTray();
            }
            else if (act == "min")
            {
                WindowState = FormWindowState.Minimized;
            }
            else
            {
                exiting = true;
                Close();
            }
        }

        private void ToggleMaximize()
        {
            if (WindowState == FormWindowState.Maximized) WindowState = FormWindowState.Normal;
            else WindowState = FormWindowState.Maximized;
            UpdateWindowRegion();
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (e.CloseReason == CloseReason.UserClosing && !exiting)
            {
                string act = settings.CloseAction ?? "exit";
                if (act == "tray")
                {
                    e.Cancel = true;
                    HideToTray();
                    return;
                }
                if (act == "min")
                {
                    e.Cancel = true;
                    WindowState = FormWindowState.Minimized;
                    return;
                }
            }
            exiting = true;
            UnregisterAllHotKeys();
            try { SetThreadExecutionState(0x80000000); } catch { }
            if (uiTimer != null) uiTimer.Stop();
            DisposeThumbCache();
            try { if (trayIcon != null) { trayIcon.Visible = false; trayIcon.Dispose(); } } catch { }
            try { if (switchPill != null) { switchPill.Close(); switchPill.Dispose(); } } catch { }
            try { if (host != null) host.Shutdown(); } catch { }
            base.OnFormClosing(e);
        }

        // ---------------- Mouse ----------------

        private HitRegion FindHit(Point p)
        {
            for (int i = hits.Count - 1; i >= 0; i--)
            {
                if (hits[i].Rect.Contains(p)) return hits[i];
            }
            return null;
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            HitRegion h = FindHit(e.Location);
            string key = h != null ? h.Key : "";
            if (key != hoverKey)
            {
                hoverKey = key;
                hoverSince = DateTime.Now;
                tooltipShownFor = "";
                Cursor = h != null ? Cursors.Hand : Cursors.Default;
                Invalidate();
            }
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            base.OnMouseLeave(e);
            if (hoverKey.Length > 0)
            {
                hoverKey = "";
                tooltipShownFor = "";
                Cursor = Cursors.Default;
                Invalidate();
            }
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button == MouseButtons.Right)
            {
                if (dialogMode != 0) return;
                if (ctxMenuOpen) { CloseContextMenu(); return; }
                HitRegion rh = FindHit(e.Location);
                string did = ContextDeviceIdFromHit(rh);
                if (did.Length > 0)
                {
                    recentMenuOpen = false;
                    selectedRecentId = did;
                    bool stayOnAllDevices = rh != null && rh.Key.StartsWith("all_card_", StringComparison.Ordinal);
                    if (page != 0 && !stayOnAllDevices) { page = 0; LayoutInputs(); }
                    ctxMenuId = did;
                    ctxMenuAt = e.Location;
                    ctxMenuOpen = true;
                    hoverKey = "";
                    tooltipShownFor = "";
                    Invalidate();
                }
                return;
            }
            if (e.Button != MouseButtons.Left) return;
            if (ctxMenuOpen)
            {
                HitRegion ch = FindHit(e.Location);
                if (ch == null || !ch.Key.StartsWith("ctx_", StringComparison.Ordinal))
                {
                    CloseContextMenu();
                    return;
                }
            }
            HitRegion h = FindHit(e.Location);
            if (h != null)
            {
                pressedKey = h.Key;
                return;
            }
            if (e.Y < TopH && dialogMode == 0)
            {
                ReleaseCapture();
                SendMessage(Handle, WM_NCLBUTTONDOWN, (IntPtr)HTCAPTION, IntPtr.Zero);
            }
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            if (e.Button != MouseButtons.Left) return;
            string pk = pressedKey;
            pressedKey = "";
            if (pk.Length == 0) return;
            HitRegion h = FindHit(e.Location);
            if (h != null && h.Key == pk && h.Click != null)
            {
                try { h.Click(); } catch { }
            }
            Invalidate();
        }

        protected override void OnMouseDoubleClick(MouseEventArgs e)
        {
            base.OnMouseDoubleClick(e);
            if (e.Button == MouseButtons.Left && e.Y < TopH && FindHit(e.Location) == null && dialogMode == 0)
            {
                ToggleMaximize();
            }
        }

        protected override void OnMouseWheel(MouseEventArgs e)
        {
            base.OnMouseWheel(e);
            if (dialogMode != 0) return;
            if (page == 4)
            {
                if (settingsMaxScroll <= 0) return;
                int step = 64;
                int nextS = settingsScroll + (e.Delta > 0 ? -step : step);
                if (nextS < 0) nextS = 0;
                if (nextS > settingsMaxScroll) nextS = settingsMaxScroll;
                if (nextS != settingsScroll)
                {
                    settingsScroll = nextS;
                    LayoutInputs();
                    Invalidate();
                }
                return;
            }
            if (page != 2) return;
            int w = ClientSize.Width;
            int h = ClientSize.Height;
            Rectangle addCard, listCard, fidR, fnoteR, favBtnR;
            AllDevicesLayout(w, h, out addCard, out listCard, out fidR, out fnoteR, out favBtnR);
            int cols;
            float cardW, cardH, gap;
            int visibleRows;
            AllDevicesGridMetrics(listCard.Width, listCard.Height, out cols, out cardW, out cardH, out gap, out visibleRows);
            int totalRows = (GetSidebarDevices().Count + cols - 1) / cols;
            int maxScroll = Math.Max(0, totalRows - visibleRows);
            if (maxScroll <= 0) return;
            int delta = e.Delta > 0 ? -1 : 1;
            int next = allDevicesScroll + delta;
            if (next < 0) next = 0;
            if (next > maxScroll) next = maxScroll;
            if (next != allDevicesScroll)
            {
                allDevicesScroll = next;
                Invalidate();
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (dialogMode == 3)
            {
                e.SuppressKeyPress = true;
                e.Handled = true;
                Keys code = (Keys)e.KeyValue;
                if (code == Keys.Escape) { CloseDialog(); return; }
                if (IsModifierKey(code)) return;
                if (code == Keys.Back || code == Keys.Delete)
                {
                    shortcutCaptureCombo = "";
                    shortcutCaptureError = "";
                    Invalidate();
                    return;
                }
                if (code == Keys.Enter && !e.Control && !e.Alt)
                {
                    if (shortcutCaptureCombo.Length > 0) SaveShortcutDialog();
                    else CloseDialog();
                    return;
                }
                string combo = BuildComboFromEvent(e.Control, e.Alt, e.Shift, e.KeyValue);
                if (combo.Length > 0)
                {
                    shortcutCaptureCombo = combo;
                    shortcutCaptureError = "";
                    Invalidate();
                }
                return;
            }
            if (e.KeyCode == Keys.Escape)
            {
                if (dialogMode != 0) CloseDialog();
                else if (ctxMenuOpen) CloseContextMenu();
            }
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == 0x8001)
            {
                RestoreFromTray();
                return;
            }
            if (m.Msg == 0x0312)
            {
                m.Result = IntPtr.Zero;
                return;
            }
            // Allow resizing borderless window at edges.
            if (m.Msg == 0x84 && WindowState == FormWindowState.Normal)
            {
                base.WndProc(ref m);
                if ((int)m.Result == 1)
                {
                    Point pt = PointToClient(Cursor.Position);
                    int edge = 6;
                    bool left = pt.X <= edge;
                    bool right = pt.X >= ClientSize.Width - edge;
                    bool top = pt.Y <= edge;
                    bool bottom = pt.Y >= ClientSize.Height - edge;
                    if (left && top) m.Result = (IntPtr)13;
                    else if (right && top) m.Result = (IntPtr)14;
                    else if (left && bottom) m.Result = (IntPtr)16;
                    else if (right && bottom) m.Result = (IntPtr)17;
                    else if (left) m.Result = (IntPtr)10;
                    else if (right) m.Result = (IntPtr)11;
                    else if (top) m.Result = (IntPtr)12;
                    else if (bottom) m.Result = (IntPtr)15;
                }
                return;
            }
            base.WndProc(ref m);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                if (uiTimer != null) uiTimer.Dispose();
                if (trayIcon != null) trayIcon.Dispose();
                foreach (KeyValuePair<string, Font> pair in fonts)
                {
                    try { pair.Value.Dispose(); } catch { }
                }
                fonts.Clear();
            }
            base.Dispose(disposing);
        }
    }
}








