using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

namespace CrossDeskUU
{
    internal sealed class CliResult
    {
        public bool Ok;
        public string Json = "";
        public string Error = "";
    }

    internal sealed class RecentEntry
    {
        public string Id;
        public string Time;
        public RecentEntry() { }
        public RecentEntry(string id, string time) { Id = id; Time = time; }
    }

    internal sealed class AccountDeviceEntry
    {
        public string Id = "";
        public string Name = "";
        public string MachineName = "";
        public string Alias = "";
        public bool Online;
        public long LastSeen;
    }

    internal sealed class FavEntry
    {
        public string Id;
        public string Note;
        public FavEntry() { }
        public FavEntry(string id, string note) { Id = id; Note = note; }
    }

    internal sealed class ShortcutItem
    {
        public string Id;
        public string Label;
        public string DefaultKey;
        public ShortcutItem(string id, string label, string defaultKey)
        {
            Id = id;
            Label = label;
            DefaultKey = defaultKey;
        }
    }

    internal static class ShortcutCatalog
    {
        public static readonly List<ShortcutItem> Items = Build();

        private static List<ShortcutItem> Build()
        {
            List<ShortcutItem> list = new List<ShortcutItem>();
            list.Add(new ShortcutItem("mouse_unlock", "使用被控端鼠标/解锁鼠标", "Ctrl+Alt+Enter"));
            list.Add(new ShortcutItem("privacy_release", "被控时解除防窥模式", "Ctrl+Alt+P"));
            list.Add(new ShortcutItem("screen_prev", "切换上一个屏幕", "Ctrl+Alt+Left"));
            list.Add(new ShortcutItem("screen_next", "切换下一个屏幕", "Ctrl+Alt+Right"));
            list.Add(new ShortcutItem("fullscreen", "远控窗口全屏/窗口化", "Ctrl+Alt+F"));
            list.Add(new ShortcutItem("float_ball", "显示/隐藏悬浮球", "Ctrl+Alt+G"));
            list.Add(new ShortcutItem("mute", "控制端静音/取消静音", ""));
            list.Add(new ShortcutItem("boss_key", "老板键（隐藏/显示所有客户端窗口）", ""));
            list.Add(new ShortcutItem("send_cad", "发送 Ctrl+Alt+Delete 组合键", ""));
            list.Add(new ShortcutItem("file_transfer", "打开文件传输功能", ""));
            list.Add(new ShortcutItem("privacy_screen", "开启/关闭隐私屏保", ""));
            list.Add(new ShortcutItem("exit_remote", "立即退出远控", ""));
            list.Add(new ShortcutItem("switch_window", "切换远控窗口", ""));
            list.Add(new ShortcutItem("net_status", "显示/隐藏网络状态", ""));
            list.Add(new ShortcutItem("mini_window", "进入/退出小窗模式", "Ctrl+Alt+U"));
            list.Add(new ShortcutItem("view_mode", "切换观看/操控模式", "Alt+Shift+V"));
            list.Add(new ShortcutItem("toolbar", "显示/隐藏工具栏", "Ctrl+\\"));
            list.Add(new ShortcutItem("annotate", "开关批注", "Alt+Shift+D"));
            return list;
        }

        public static string DefaultFor(string id)
        {
            for (int i = 0; i < Items.Count; i++) if (Items[i].Id == id) return Items[i].DefaultKey;
            return "";
        }

        public static string LabelFor(string id)
        {
            for (int i = 0; i < Items.Count; i++) if (Items[i].Id == id) return Items[i].Label;
            return "";
        }

        public static bool Contains(string id)
        {
            for (int i = 0; i < Items.Count; i++) if (Items[i].Id == id) return true;
            return false;
        }
    }

    internal sealed class AppSettings
    {
        public bool Dark;
        public bool AutoAssist = true;
        public bool MinimizeToTray = false;
        public string CloseAction = "tray";
        public bool ShowPassword = true;
        public bool AutoStart;
        public bool WakeOnLan;
        public bool KeepAwake;
        public bool AutoUpdate;
        public bool DragFileFloat;
        public bool ClipboardDetect = true;
        public string TransferPath = "";
        public bool PrivacyScreen;
        public bool PrivacyLocalUnlock = true;
        public bool PrivacyBlack;
        public bool LockOnDisconnect;
        public bool TrustedOnly;
        public bool EnableSrtp = true;
        public bool MuteLocalAudio;
        public bool TurnEnabled = true;
        public string TurnMode = "auto";
        public bool IpDirect = true;
        public bool IpDirectOnly;
        public bool RealtimeRate = true;
        public int ProxyMode = 0;
        public string ProxyUrl = "";
        public string ServerHost = "public";
        public string UpdateUrl = "";
        public string CertPath = "";
        public string AccountUser = "";
        public string AccountToken = "";
        public Dictionary<string, string> Shortcuts = new Dictionary<string, string>();
        public string MacWin = "Command";
        public string MacAlt = "Option";
        public string MacCtrl = "Control";
        public List<RecentEntry> Recent = new List<RecentEntry>();
        public List<FavEntry> Favorites = new List<FavEntry>();
        public List<AccountDeviceEntry> AccountDevices = new List<AccountDeviceEntry>();
        public Dictionary<string, string> Names = new Dictionary<string, string>();
        public Dictionary<string, string> Codes = new Dictionary<string, string>();

        public static string DefaultTransferPath
        {
            get
            {
                return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Downloads", "CrossDesk");
            }
        }

        public static string Dir
        {
            get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CrossDeskUU"); }
        }

        public static string FilePath
        {
            get { return Path.Combine(Dir, "settings.ini"); }
        }

        public static AppSettings Load()
        {
            AppSettings s = new AppSettings();
            try
            {
                if (!File.Exists(FilePath)) return s;
                foreach (string raw in File.ReadAllLines(FilePath, Encoding.UTF8))
                {
                    string line = raw.Trim();
                    if (line.Length == 0 || line.StartsWith("#", StringComparison.Ordinal)) continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    string k = line.Substring(0, eq).Trim();
                    string v = line.Substring(eq + 1).Trim();
                    if (k == "theme") s.Dark = string.Equals(v, "dark", StringComparison.OrdinalIgnoreCase);
                    else if (k == "auto_assist") s.AutoAssist = v != "0";
                    else if (k == "minimize_to_tray") { s.MinimizeToTray = v == "1"; if (s.MinimizeToTray) s.CloseAction = "tray"; }
                    else if (k == "close_action") s.CloseAction = v;
                    else if (k == "show_password") s.ShowPassword = v != "0";
                    else if (k == "auto_start") s.AutoStart = v == "1";
                    else if (k == "wake_on_lan") s.WakeOnLan = v == "1";
                    else if (k == "keep_awake") s.KeepAwake = v == "1";
                    else if (k == "auto_update") s.AutoUpdate = v == "1";
                    else if (k == "drag_file_float") s.DragFileFloat = v == "1";
                    else if (k == "clipboard_detect") s.ClipboardDetect = v != "0";
                    else if (k == "transfer_path") s.TransferPath = v.Replace("\r", "").Replace("\n", " ");
                    else if (k == "privacy_screen") s.PrivacyScreen = v == "1";
                    else if (k == "privacy_local_unlock") s.PrivacyLocalUnlock = v != "0";
                    else if (k == "privacy_black") s.PrivacyBlack = v == "1";
                    else if (k == "lock_on_disconnect") s.LockOnDisconnect = v == "1";
                    else if (k == "trusted_only") s.TrustedOnly = v == "1";
                    else if (k == "enable_srtp") s.EnableSrtp = v != "0";
                    else if (k == "mute_local_audio") s.MuteLocalAudio = v == "1";
                    else if (k == "turn_enabled") s.TurnEnabled = v != "0";
                    else if (k == "turn_mode") s.TurnMode = v;
                    else if (k == "ip_direct") s.IpDirect = v != "0";
                    else if (k == "ip_direct_only") s.IpDirectOnly = v == "1";
                    else if (k == "realtime_rate") s.RealtimeRate = v != "0";
                    else if (k == "proxy_mode") int.TryParse(v, out s.ProxyMode);
                    else if (k == "proxy_url") s.ProxyUrl = v;
                    else if (k == "server_host") s.ServerHost = v;
                    else if (k == "update_url") s.UpdateUrl = v;
                    else if (k == "cert_path") s.CertPath = v;
                    else if (k == "account_user") s.AccountUser = v;
                    else if (k == "account_token") s.AccountToken = v;
                    else if (k == "mac_win") s.MacWin = v;
                    else if (k == "mac_alt") s.MacAlt = v;
                    else if (k == "mac_ctrl") s.MacCtrl = v;
                    else if (k.StartsWith("shortcut_", StringComparison.Ordinal))
                    {
                        string sid = k.Substring("shortcut_".Length);
                        if (ShortcutCatalog.Contains(sid)) s.Shortcuts[sid] = v == "none" ? "" : v;
                    }
                    else if (k.StartsWith("recent_id_", StringComparison.Ordinal))
                    {
                        string idx = k.Substring("recent_id_".Length);
                        string time = "";
                        foreach (string l2 in File.ReadAllLines(FilePath, Encoding.UTF8))
                        {
                            string t2 = l2.Trim();
                            if (t2.StartsWith("recent_time_" + idx + "=", StringComparison.Ordinal))
                            {
                                time = t2.Substring(("recent_time_" + idx + "=").Length).Trim();
                            }
                        }
                        if (Regex.IsMatch(v, "^[0-9]{9}$")) s.Recent.Add(new RecentEntry(v, time));
                    }
                    else if (k.StartsWith("code_", StringComparison.Ordinal))
                    {
                        string cid = k.Substring("code_".Length);
                        string cv = v.Trim().ToUpperInvariant();
                        if (Regex.IsMatch(cid, "^[0-9]{9}$") && Regex.IsMatch(cv, "^[A-Z0-9]{6}$")) s.Codes[cid] = cv;
                    }
                    else if (k.StartsWith("name_", StringComparison.Ordinal))
                    {
                        string nid = k.Substring("name_".Length);
                        if (Regex.IsMatch(nid, "^[0-9]{9}$") && v.Length > 0) s.Names[nid] = v;
                    }
                    else if (k.StartsWith("fav_id_", StringComparison.Ordinal))
                    {
                        string idx = k.Substring("fav_id_".Length);
                        string note = "";
                        foreach (string l2 in File.ReadAllLines(FilePath, Encoding.UTF8))
                        {
                            string t2 = l2.Trim();
                            if (t2.StartsWith("fav_note_" + idx + "=", StringComparison.Ordinal))
                            {
                                note = t2.Substring(("fav_note_" + idx + "=").Length).Trim();
                            }
                        }
                        if (Regex.IsMatch(v, "^[0-9]{9}$")) s.Favorites.Add(new FavEntry(v, note));
                    }
                    else if (k.StartsWith("acctdev_id_", StringComparison.Ordinal))
                    {
                        string idx = k.Substring("acctdev_id_".Length);
                        string dname = "";
                        string dmachine = "";
                        string dalias = "";
                        bool donline = false;
                        long dseen = 0;
                        foreach (string l2 in File.ReadAllLines(FilePath, Encoding.UTF8))
                        {
                            string t2 = l2.Trim();
                            string p2 = "acctdev_name_" + idx + "=";
                            string p2b = "acctdev_machine_" + idx + "=";
                            string p3 = "acctdev_alias_" + idx + "=";
                            string p4 = "acctdev_online_" + idx + "=";
                            string p5 = "acctdev_seen_" + idx + "=";
                            if (t2.StartsWith(p2, StringComparison.Ordinal)) dname = t2.Substring(p2.Length).Trim();
                            else if (t2.StartsWith(p2b, StringComparison.Ordinal)) dmachine = t2.Substring(p2b.Length).Trim();
                            else if (t2.StartsWith(p3, StringComparison.Ordinal)) dalias = t2.Substring(p3.Length).Trim();
                            else if (t2.StartsWith(p4, StringComparison.Ordinal)) donline = t2.Substring(p4.Length).Trim() == "1";
                            else if (t2.StartsWith(p5, StringComparison.Ordinal)) long.TryParse(t2.Substring(p5.Length).Trim(), out dseen);
                        }
                        if (Regex.IsMatch(v, "^[0-9]{9}$"))
                        {
                            AccountDeviceEntry ad = new AccountDeviceEntry();
                            ad.Id = v;
                            ad.Name = dname;
                            ad.MachineName = dmachine;
                            ad.Alias = dalias;
                            ad.Online = donline;
                            ad.LastSeen = dseen;
                            s.AccountDevices.Add(ad);
                        }
                    }
                }
            }
            catch { }
            s.Normalize();
            return s;
        }

        public void Normalize()
        {
            if (string.IsNullOrEmpty(CloseAction) || (CloseAction != "tray" && CloseAction != "min" && CloseAction != "exit")) CloseAction = MinimizeToTray ? "tray" : "exit";
            if (string.IsNullOrEmpty(TransferPath)) TransferPath = DefaultTransferPath;
            if (string.IsNullOrEmpty(ServerHost) || ServerHost.Trim().Length == 0) ServerHost = EngineHost.ServerArg;
            else ServerHost = ServerHost.Trim();
            if (string.IsNullOrEmpty(UpdateUrl) || UpdateUrl.Trim().Length == 0) UpdateUrl = EngineHost.UpdateManifestUrl;
            else UpdateUrl = UpdateUrl.Trim();
            if (string.IsNullOrEmpty(TurnMode)) TurnMode = "auto";
            TurnMode = TurnMode.Trim().ToLowerInvariant();
            if (TurnMode != "off" && TurnMode != "auto" && TurnMode != "udp" && TurnMode != "tcp" && TurnMode != "relay") TurnMode = "auto";
            if (ProxyMode < 0 || ProxyMode > 3) ProxyMode = 0;
            if (string.IsNullOrEmpty(CertPath)) CertPath = "";
            CertPath = CertPath.Trim();
            if (AccountUser == null) AccountUser = "";
            AccountUser = AccountUser.Trim();
            if (AccountToken == null) AccountToken = "";
            AccountToken = AccountToken.Trim();
            if (AccountToken.Length == 0) AccountUser = "";
            if (MacWin != "Command" && MacWin != "Option" && MacWin != "Control" && MacWin != "None") MacWin = "Command";
            if (MacAlt != "Command" && MacAlt != "Option" && MacAlt != "Control" && MacAlt != "None") MacAlt = "Option";
            if (MacCtrl != "Command" && MacCtrl != "Option" && MacCtrl != "Control" && MacCtrl != "None") MacCtrl = "Control";
            if (Shortcuts == null) Shortcuts = new Dictionary<string, string>();
            for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
            {
                ShortcutItem it = ShortcutCatalog.Items[i];
                if (!Shortcuts.ContainsKey(it.Id)) Shortcuts[it.Id] = it.DefaultKey;
            }
            List<string> seen = new List<string>();
            for (int i = 0; i < Recent.Count; i++)
            {
                string id = Recent[i] != null ? (Recent[i].Id ?? "").Trim() : "";
                if (id.Length == 0 || seen.Contains(id)) { Recent.RemoveAt(i); i--; continue; }
                seen.Add(id);
                Recent[i].Id = id;
            }
            seen.Clear();
            for (int i = 0; i < Favorites.Count; i++)
            {
                string id = Favorites[i] != null ? (Favorites[i].Id ?? "").Trim() : "";
                if (id.Length == 0 || seen.Contains(id)) { Favorites.RemoveAt(i); i--; continue; }
                seen.Add(id);
                Favorites[i].Id = id;
            }
            if (AccountDevices == null) AccountDevices = new List<AccountDeviceEntry>();
            seen.Clear();
            for (int i = 0; i < AccountDevices.Count; i++)
            {
                AccountDeviceEntry ad = AccountDevices[i];
                string aid = ad != null ? (ad.Id ?? "").Trim() : "";
                if (!Regex.IsMatch(aid, "^[0-9]{9}$") || seen.Contains(aid)) { AccountDevices.RemoveAt(i); i--; continue; }
                seen.Add(aid);
                ad.Id = aid;
                ad.Name = (ad.Name ?? "").Trim();
                if (ad.Name.Length > 40) ad.Name = ad.Name.Substring(0, 40);
                ad.MachineName = (ad.MachineName ?? "").Trim();
                if (ad.MachineName.Length > 40) ad.MachineName = ad.MachineName.Substring(0, 40);
                ad.Alias = (ad.Alias ?? "").Trim();
                if (ad.Alias.Length > 12) ad.Alias = ad.Alias.Substring(0, 12);
            }
        }

        public void Save()
        {
            try
            {
                Normalize();
                Directory.CreateDirectory(Dir);
                StringBuilder sb = new StringBuilder();
                sb.AppendLine("theme=" + (Dark ? "dark" : "light"));
                sb.AppendLine("auto_assist=" + (AutoAssist ? "1" : "0"));
                sb.AppendLine("minimize_to_tray=" + (CloseAction == "tray" ? "1" : "0"));
                sb.AppendLine("close_action=" + (CloseAction ?? "tray"));
                sb.AppendLine("show_password=" + (ShowPassword ? "1" : "0"));
                sb.AppendLine("auto_start=" + (AutoStart ? "1" : "0"));
                sb.AppendLine("wake_on_lan=" + (WakeOnLan ? "1" : "0"));
                sb.AppendLine("keep_awake=" + (KeepAwake ? "1" : "0"));
                sb.AppendLine("auto_update=" + (AutoUpdate ? "1" : "0"));
                sb.AppendLine("drag_file_float=" + (DragFileFloat ? "1" : "0"));
                sb.AppendLine("clipboard_detect=" + (ClipboardDetect ? "1" : "0"));
                sb.AppendLine("transfer_path=" + ((TransferPath ?? "").Replace("\r", "").Replace("\n", " ")));
                sb.AppendLine("privacy_screen=" + (PrivacyScreen ? "1" : "0"));
                sb.AppendLine("privacy_local_unlock=" + (PrivacyLocalUnlock ? "1" : "0"));
                sb.AppendLine("privacy_black=" + (PrivacyBlack ? "1" : "0"));
                sb.AppendLine("lock_on_disconnect=" + (LockOnDisconnect ? "1" : "0"));
                sb.AppendLine("trusted_only=" + (TrustedOnly ? "1" : "0"));
                sb.AppendLine("enable_srtp=" + (EnableSrtp ? "1" : "0"));
                sb.AppendLine("mute_local_audio=" + (MuteLocalAudio ? "1" : "0"));
                sb.AppendLine("turn_enabled=" + (TurnEnabled ? "1" : "0"));
                sb.AppendLine("turn_mode=" + (TurnMode ?? "auto"));
                sb.AppendLine("ip_direct=" + (IpDirect ? "1" : "0"));
                sb.AppendLine("ip_direct_only=" + (IpDirectOnly ? "1" : "0"));
                sb.AppendLine("realtime_rate=" + (RealtimeRate ? "1" : "0"));
                sb.AppendLine("proxy_mode=" + ProxyMode);
                sb.AppendLine("proxy_url=" + (ProxyUrl ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("server_host=" + (ServerHost ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("update_url=" + (UpdateUrl ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("cert_path=" + (CertPath ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("account_user=" + (AccountUser ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("account_token=" + (AccountToken ?? "").Replace("\r", "").Replace("\n", " "));
                sb.AppendLine("mac_win=" + (MacWin ?? "Command"));
                sb.AppendLine("mac_alt=" + (MacAlt ?? "Option"));
                sb.AppendLine("mac_ctrl=" + (MacCtrl ?? "Control"));
                for (int i = 0; i < ShortcutCatalog.Items.Count; i++)
                {
                    ShortcutItem sit = ShortcutCatalog.Items[i];
                    string sv = "";
                    if (Shortcuts != null && Shortcuts.TryGetValue(sit.Id, out sv)) sv = sv ?? "";
                    sb.AppendLine("shortcut_" + sit.Id + "=" + (sv.Length == 0 ? "none" : sv));
                }
                for (int i = 0; i < Recent.Count && i < 12; i++)
                {
                    sb.AppendLine("recent_id_" + i + "=" + Recent[i].Id);
                    sb.AppendLine("recent_time_" + i + "=" + (Recent[i].Time ?? "").Replace("\r", "").Replace("\n", " "));
                }
                for (int i = 0; i < Favorites.Count && i < 20; i++)
                {
                    string note = (Favorites[i].Note ?? "").Replace("\r", "").Replace("\n", " ").Replace("=", " ");
                    sb.AppendLine("fav_id_" + i + "=" + Favorites[i].Id);
                    sb.AppendLine("fav_note_" + i + "=" + note);
                }
                for (int i = 0; i < AccountDevices.Count && i < 40; i++)
                {
                    AccountDeviceEntry ad = AccountDevices[i];
                    if (ad == null || !Regex.IsMatch(ad.Id ?? "", "^[0-9]{9}$")) continue;
                    string an = (ad.Name ?? "").Replace("\r", "").Replace("\n", " ").Replace("=", " ");
                    string am = (ad.MachineName ?? "").Replace("\r", "").Replace("\n", " ").Replace("=", " ");
                    string aa = (ad.Alias ?? "").Replace("\r", "").Replace("\n", " ").Replace("=", " ");
                    sb.AppendLine("acctdev_id_" + i + "=" + ad.Id);
                    sb.AppendLine("acctdev_name_" + i + "=" + an);
                    sb.AppendLine("acctdev_machine_" + i + "=" + am);
                    sb.AppendLine("acctdev_alias_" + i + "=" + aa);
                    sb.AppendLine("acctdev_online_" + i + "=" + (ad.Online ? "1" : "0"));
                    sb.AppendLine("acctdev_seen_" + i + "=" + ad.LastSeen);
                }
                foreach (KeyValuePair<string, string> pair in Names)
                {
                    if (!Regex.IsMatch(pair.Key ?? "", "^[0-9]{9}$")) continue;
                    string nv = (pair.Value ?? "").Trim().Replace("\r", "").Replace("\n", " ").Replace("=", " ");
                    if (nv.Length > 0) sb.AppendLine("name_" + pair.Key + "=" + nv);
                }
                foreach (KeyValuePair<string, string> pair in Codes)
                {
                    string codeId = pair.Key ?? "";
                    string codeVal = (pair.Value ?? "").Trim().ToUpperInvariant();
                    if (!Regex.IsMatch(codeId, "^[0-9]{9}$") || !Regex.IsMatch(codeVal, "^[A-Z0-9]{6}$")) continue;
                    sb.AppendLine("code_" + codeId + "=" + codeVal);
                }
                File.WriteAllText(FilePath, sb.ToString(), new UTF8Encoding(false));
            }
            catch { }
        }
    }

    internal sealed class EngineHost
    {
        public const string ServerArg = "public";
        public const string ReleaseTag = "v1.7.13-4-20261221";
        public const string ClientVersion = "2.3.2";
        public const string UpdateManifestUrl = "https://example.com/crossdesk-uu/latest.json";

        private readonly AppSettings settings;
        private readonly string baseDir;
        private readonly string appDir;
        private readonly string dataDir;
        private readonly string cfgPath;
        private readonly string payloadZip;
        private readonly string rootCerPath;
        private readonly string markerPath;

        private readonly object stateLock = new object();
        private Thread worker;
        private Process guiProc;
        private Process currentCli;
        private Process certProc;
        private IntPtr mainHwnd = IntPtr.Zero;
        private volatile bool stopping;
        private volatile bool engineWanted;
        private volatile bool engineRevealed;
        private volatile bool connectReveal;
        private volatile bool restartRequested;
        private int lastEngineTrayDelete;

        private readonly Action<string, string> onState;
        private readonly Action<string, string> onIdentity;
        private int stateVersion = 0;

        public EngineHost(AppSettings cfg, Action<string, string> stateCb, Action<string, string> identityCb)
        {
            settings = cfg;
            baseDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CrossDeskUU");
            appDir = Path.Combine(baseDir, "app");
            dataDir = Path.Combine(appDir, "data");
            cfgPath = Path.Combine(dataDir, "config.ini");
            payloadZip = Path.Combine(baseDir, "payload.zip");
            rootCerPath = Path.Combine(baseDir, "root.cer");
            markerPath = Path.Combine(baseDir, "payload.version");
            onState = stateCb;
            onIdentity = identityCb;
            engineWanted = cfg.AutoAssist;
        }

        public string AppDir { get { return appDir; } }
        public IntPtr MainHwnd { get { return mainHwnd; } }

        public string ServerAddress
        {
            get
            {
                string s = settings != null ? (settings.ServerHost ?? "").Trim() : "";
                if (s.Length == 0) s = ServerArg;
                return s;
            }
        }

        public string CurrentUpdateManifestUrl
        {
            get
            {
                string u = settings != null ? (settings.UpdateUrl ?? "").Trim() : "";
                if (u.Length == 0) u = UpdateManifestUrl;
                return u;
            }
        }

        public void RequestRestart()
        {
            if (!engineWanted || stopping) return;
            restartRequested = true;
            lock (stateLock)
            {
                currentOnline = false;
                KillProcessQuiet(currentCli);
                KillProcessQuiet(certProc);
                KillProcessQuiet(guiProc);
            }
            KillAppProcesses();
            PostState("starting", "正在应用新的服务器配置…");
        }

        public bool IsOnline
        {
            get
            {
                lock (stateLock) { return currentOnline; }
            }
        }
        private bool currentOnline = false;

        public bool IsWanted { get { return engineWanted; } }

        public void Start()
        {
            worker = new Thread(WorkerMain);
            worker.SetApartmentState(ApartmentState.STA);
            worker.IsBackground = true;
            worker.Name = "CrossDeskEngineHost";
            worker.Start();
        }

        public void Shutdown()
        {
            stopping = true;
            engineWanted = false;
            lock (stateLock)
            {
                KillProcessQuiet(currentCli);
                KillProcessQuiet(certProc);
                KillProcessQuiet(guiProc);
            }
            KillAppProcesses();
        }

        public void SetAssist(bool on)
        {
            if (on)
            {
                engineWanted = true;
            }
            else
            {
                engineWanted = false;
                lock (stateLock)
                {
                    currentOnline = false;
                    KillProcessQuiet(currentCli);
                    KillProcessQuiet(certProc);
                    KillProcessQuiet(guiProc);
                }
                KillAppProcesses();
            }
        }

        public void KeepHidden()
        {
            if (engineRevealed) return;
            IntPtr h = mainHwnd;
            Process gp = guiProc;
            if (h != IntPtr.Zero) EnsureStealth(h);
            if (gp != null)
            {
                try { if (!gp.HasExited) HideCrossDeskMain(gp.Id); } catch { }
            }
            if (Environment.TickCount - lastEngineTrayDelete > 1500)
            {
                lastEngineTrayDelete = Environment.TickCount;
                RemoveEngineTrayIcon();
            }
        }

        // Keep the official engine window "visible" to its own event loop (so presence
        // probes and UI automation stay responsive) while making it fully transparent,
        // click-through and absent from the taskbar / Alt+Tab.
        private void EnsureStealth(IntPtr h, bool showIfHidden = true)
        {
            if (h == IntPtr.Zero) return;
            try
            {
                long ex = GetWindowLongPtr(h, GWL_EXSTYLE).ToInt64();
                long want = ex | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
                want &= ~WS_EX_APPWINDOW;
                if (want != ex)
                {
                    SetWindowLongPtr(h, GWL_EXSTYLE, new IntPtr(want));
                    SetWindowPos(h, IntPtr.Zero, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                }
                SetLayeredWindowAttributes(h, 0, 0, LWA_ALPHA);
                if (showIfHidden && !IsWindowVisible(h)) ShowWindow(h, SW_SHOWNOACTIVATE);
            }
            catch { }
        }

        public void BeginConnectUi(int x, int y)
        {
            connectReveal = false;
            IntPtr h = mainHwnd;
            if (h == IntPtr.Zero)
            {
                Process gp = guiProc;
                if (gp != null) h = FindMainWindow(gp.Id);
                if (h != IntPtr.Zero) mainHwnd = h;
            }
            if (h == IntPtr.Zero) return;
            EnsureStealth(h);
        }

        public void EndConnectUi()
        {
            connectReveal = false;
            KeepHidden();
        }

        public void HideEngine()
        {
            engineRevealed = false;
            connectReveal = false;
            KeepHidden();
        }

        private void RemoveEngineTrayIcon()
        {
            Process gp = guiProc;
            if (gp == null) return;
            int pid = 0;
            try { pid = gp.Id; } catch { return; }
            IntPtr trayHwnd = IntPtr.Zero;
            EnumWindows(delegate(IntPtr h, IntPtr l)
            {
                uint p;
                GetWindowThreadProcessId(h, out p);
                if ((int)p != pid) return true;
                StringBuilder cb = new StringBuilder(128);
                GetClassName(h, cb, 128);
                if (cb.ToString() == "CrossDesk.TrayMessageWindow")
                {
                    trayHwnd = h;
                    return false;
                }
                return true;
            }, IntPtr.Zero);
            if (trayHwnd == IntPtr.Zero) return;
            try
            {
                NOTIFYICONDATAW nid = new NOTIFYICONDATAW();
                nid.cbSize = 976;
                nid.hWnd = trayHwnd;
                nid.uID = 1;
                Shell_NotifyIconW(2, ref nid);
            }
            catch { }
        }

        public void RevealEngine()
        {
            engineRevealed = true;
            IntPtr h = mainHwnd;
            if (h == IntPtr.Zero)
            {
                Process gp = guiProc;
                if (gp != null) h = FindMainWindow(gp.Id);
            }
            if (h != IntPtr.Zero)
            {
                mainHwnd = h;
                EngineUi.RevealWindow(h);
            }
        }

        public void ReclaimEngine()
        {
            engineRevealed = false;
            KeepHidden();
        }

        public bool RefreshPassword(string newPwd, Action<bool, string> done)
        {
            // Runs synchronously; call from a background thread.
            if (!IsOnline) { done(false, "远程引擎尚未就绪"); return false; }
            CliResult r = RunCliWithBusyRetry("--device-set-password", newPwd, 30000);
            bool ok = r.Ok && r.Json.IndexOf("\"password_changed\":true", StringComparison.Ordinal) >= 0;
            if (ok)
            {
                lock (stateLock) { currentPassword = newPwd; }
                if (onIdentity != null) onIdentity(currentId, newPwd);
                done(true, "");
                return true;
            }
            done(false, FriendlyError(r.Error));
            return false;
        }

        private string currentId = "";
        private string currentPassword = "";

        public string CurrentId { get { lock (stateLock) { return currentId; } } }
        public string CurrentPassword { get { lock (stateLock) { return currentPassword; } } }

        private void PostState(string state, string detail)
        {
            lock (stateLock) { currentOnline = (state == "online"); stateVersion++; }
            if (onState != null) onState(state, detail);
        }

        private void PostIdentity(string id, string pwd)
        {
            lock (stateLock)
            {
                currentId = id ?? "";
                if (pwd != null) currentPassword = pwd;
            }
            if (onIdentity != null) onIdentity(id ?? "", pwd);
        }

        private static string FriendlyError(string err)
        {
            switch (err)
            {
                case "tls_error": return "服务器证书未受信任";
                case "timeout": return "连接超时";
                case "offline": return "网络不可用";
                case "busy": return "服务忙，请稍后重试";
                case "storage_error": return "存储异常";
                case "access_denied": return "权限受限";
                case "rejected": return "请求被拒绝";
                case "confirmation_required": return "需要确认";
                case "recovery_required": return "需要恢复";
                default: return string.IsNullOrEmpty(err) ? "未知错误" : err;
            }
        }

        private bool HasForeignCrossDeskProcess()
        {
            try
            {
                string prefix = Path.GetFullPath(appDir) + Path.DirectorySeparatorChar;
                foreach (Process p in Process.GetProcessesByName("CrossDesk"))
                {
                    try
                    {
                        string path = p.MainModule.FileName;
                        if (path != null && !Path.GetFullPath(path).StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                            return true;
                    }
                    catch { }
                }
            }
            catch { }
            return false;
        }

        private void WorkerMain()
        {
            while (!stopping)
            {
                if (!engineWanted)
                {
                    Thread.Sleep(220);
                    continue;
                }
                try
                {
                    if (HasForeignCrossDeskProcess())
                    {
                        PostState("error", "检测到便携被控端或其他 CrossDesk 正在运行，请关闭其中一个");
                        Thread.Sleep(1200);
                        continue;
                    }
                    PostIdentity("", null);
                    PostState("starting", "正在准备运行组件…");
                    EnsureExtracted();
                    EnsurePrivateDataAcl();
                    if (!engineWanted) { FinishPaused(); continue; }
                    EnsureCertTrusted();
                    if (!engineWanted) { FinishPaused(); continue; }
                    KillAppProcesses();
                    Thread.Sleep(350);
                    if (!engineWanted) { FinishPaused(); continue; }

                    PostState("starting", "正在连接协助服务器…");
                    string currentServer = ServerAddress;
                    string currentTurn = settings != null ? settings.TurnMode : "auto";
                    if (currentTurn != "off" && currentTurn != "auto" && currentTurn != "udp" && currentTurn != "tcp" && currentTurn != "relay") currentTurn = "auto";
                    restartRequested = false;
                    bool serverOk = false;
                    while (!stopping && engineWanted && !serverOk)
                    {
                        if (restartRequested) { restartRequested = false; throw new Exception("restart"); }
                        CliResult r = RunCliWithBusyRetry("--device-set-server \"" + currentServer + "\"", null, 25000);
                        if (r.Ok) { serverOk = true; break; }
                        if (r.Error == "tls_error") PostState("starting", "服务器证书未受信任，正在重试…");
                        else if (r.Error == "timeout" || r.Error == "offline") PostState("starting", "正在连接协助服务器…");
                        else PostState("starting", "连接服务器失败（" + FriendlyError(r.Error) + "），正在重试…");
                        for (int i = 0; i < 10 && engineWanted && !stopping; i++) Thread.Sleep(200);
                    }
                    if (!engineWanted || stopping) { FinishPaused(); continue; }
                    if (restartRequested) { restartRequested = false; throw new Exception("restart"); }

                    RunCliWithBusyRetry("--device-set-turn " + currentTurn, null, 15000);
                    PatchConfig();

                    string pwd = GeneratePassword();
                    PostState("starting", "正在设置连接验证码…");
                    bool pwdOk = false;
                    while (!stopping && engineWanted && !pwdOk)
                    {
                        CliResult r = RunCliWithBusyRetry("--device-set-password", pwd, 30000);
                        if (r.Ok && r.Json.IndexOf("\"password_changed\":true", StringComparison.Ordinal) >= 0) { pwdOk = true; break; }
                        if (r.Error == "tls_error") PostState("starting", "服务器证书未受信任，正在重试…");
                        else if (r.Error != "timeout") PostState("starting", "设置验证码失败（" + FriendlyError(r.Error) + "），正在重试…");
                        for (int i = 0; i < 10 && engineWanted && !stopping; i++) Thread.Sleep(200);
                    }
                    if (!engineWanted || stopping) { FinishPaused(); continue; }

                    string id = "";
                    for (int i = 0; i < 12 && engineWanted && !stopping; i++)
                    {
                        CliResult r = RunCliWithBusyRetry("--device-status", null, 10000);
                        id = ExtractString(r.Json, "device_id");
                        if (id.Length == 9) break;
                        Thread.Sleep(450);
                    }
                    if (id.Length != 9)
                    {
                        if (!engineWanted) { FinishPaused(); continue; }
                        PostState("error", "获取设备 ID 失败，正在重试…");
                        Thread.Sleep(1800);
                        continue;
                    }
                    if (!engineWanted) { FinishPaused(); continue; }

                    PostIdentity(id, pwd);
                    PostState("starting", "正在启动远程协助服务…");

                    if (!StartGuiAndWaitOnline())
                    {
                        if (stopping) return;
                        if (!engineWanted) { FinishPaused(); continue; }
                        throw new Exception("gui_exited");
                    }

                    EngineUi.DismissRepairPrompt(mainHwnd);
                    KeepHidden();
                    PostState("online", "已连接服务器 " + currentServer);

                    while (!stopping && engineWanted)
                    {
                        if (restartRequested) { restartRequested = false; throw new Exception("restart"); }
                        Process gp = guiProc;
                        if (gp == null || gp.HasExited)
                        {
                            PostState("starting", "连接中断，正在重新连接…");
                            if (!StartGuiAndWaitOnline())
                            {
                                if (stopping) return;
                                if (!engineWanted) break;
                                PostState("starting", "连接中断，正在重新连接…");
                            }
                            else
                            {
                                EngineUi.DismissRepairPrompt(mainHwnd);
                                KeepHidden();
                                PostState("online", "已连接服务器 " + currentServer);
                            }
                        }
                        KeepHidden();
                        Thread.Sleep(320);
                    }
                    FinishPaused();
                }
                catch (Exception ex)
                {
                    if (stopping) return;
                    if (ex.Message == "restart")
                    {
                        restartRequested = false;
                        PostState("starting", "正在应用新的服务器配置…");
                        Thread.Sleep(350);
                        continue;
                    }
                    if (!engineWanted)
                    {
                        FinishPaused();
                        continue;
                    }
                    if (ex.Message == "cert_not_trusted" || ex.Message == "cert_failed")
                    {
                        PostState("error", "未信任服务器证书，请重试并在系统弹窗点“是”");
                    }
                    else if (ex.Message == "gui_exited")
                    {
                        PostState("error", "远程协助服务启动失败，正在重试…");
                    }
                    else if (ex.Message == "engine_conflict")
                    {
                        PostState("error", "检测到便携被控端或其他 CrossDesk 正在运行，请关闭其中一个");
                    }
                    else
                    {
                        PostState("error", "初始化失败，正在重试…");
                    }
                    for (int i = 0; i < 15 && engineWanted && !stopping; i++) Thread.Sleep(200);
                }
            }
        }

        private void FinishPaused()
        {
            lock (stateLock) { currentOnline = false; currentPassword = ""; }
            KillAppProcesses();
            mainHwnd = IntPtr.Zero;
            guiProc = null;
            if (!stopping) PostState("paused", "已暂停远程协助");
        }

        private void HideCrossDeskMain(int pid)
        {
            EnumWindows(delegate(IntPtr h, IntPtr l)
            {
                uint p;
                GetWindowThreadProcessId(h, out p);
                if ((int)p == pid)
                {
                    StringBuilder sb = new StringBuilder(256);
                    GetWindowText(h, sb, 256);
                    string t = sb.ToString();
                    if (t == "CrossDesk")
                    {
                        RECT r;
                        if (GetWindowRect(h, out r))
                        {
                            int w = r.Right - r.Left;
                            int hh = r.Bottom - r.Top;
                            if (w > 200 && hh > 120)
                            {
                                if (mainHwnd == IntPtr.Zero) mainHwnd = h;
                                if (!engineRevealed) EnsureStealth(h);
                            }
                        }
                    }
                }
                return true;
            }, IntPtr.Zero);
        }

        private IntPtr FindMainWindow(int pid)
        {
            IntPtr found = IntPtr.Zero;
            EnumWindows(delegate(IntPtr h, IntPtr l)
            {
                uint p;
                GetWindowThreadProcessId(h, out p);
                if ((int)p == pid)
                {
                    StringBuilder sb = new StringBuilder(256);
                    GetWindowText(h, sb, 256);
                    if (sb.ToString() == "CrossDesk")
                    {
                        RECT r;
                        if (GetWindowRect(h, out r) && (r.Right - r.Left) > 200 && (r.Bottom - r.Top) > 120)
                        {
                            found = h;
                            return false;
                        }
                    }
                }
                return true;
            }, IntPtr.Zero);
            return found;
        }

        // The engine requires its cache directory (and everything under it) to be
        // owned by the current user with a protected single-user DACL. Fresh
        // directories extracted by older installers may inherit Administrators as
        // owner, which makes config/toolbar/video/clipboard saves fail. Repair the
        // ACL before every launch so upgraded clients keep all remote settings.
        private void EnsurePrivateDataAcl()
        {
            try
            {
                Directory.CreateDirectory(dataDir);
                DirectoryInfo root = new DirectoryInfo(dataDir);
                HardenPrivateAcl(dataDir, true);
                DirectoryInfo[] dirs = root.GetDirectories("*", SearchOption.AllDirectories);
                foreach (DirectoryInfo d in dirs) HardenPrivateAcl(d.FullName, true);
                FileInfo[] files = root.GetFiles("*", SearchOption.AllDirectories);
                foreach (FileInfo f in files) HardenPrivateAcl(f.FullName, false);
            }
            catch { }
        }

        private static void HardenPrivateAcl(string path, bool isDirectory)
        {
            try
            {
                SecurityIdentifier sid = WindowsIdentity.GetCurrent().User;
                if (sid == null) return;
                if (isDirectory)
                {
                    DirectorySecurity sec = Directory.GetAccessControl(path, AccessControlSections.Owner | AccessControlSections.Access);
                    sec.SetOwner(sid);
                    sec.SetAccessRuleProtection(true, false);
                    List<FileSystemAccessRule> old = new List<FileSystemAccessRule>();
                    foreach (FileSystemAccessRule r in sec.GetAccessRules(true, false, typeof(SecurityIdentifier))) old.Add(r);
                    foreach (FileSystemAccessRule r in old) sec.RemoveAccessRuleSpecific(r);
                    sec.AddAccessRule(new FileSystemAccessRule(sid, FileSystemRights.FullControl,
                        InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Allow));
                    Directory.SetAccessControl(path, sec);
                }
                else
                {
                    FileSecurity sec = File.GetAccessControl(path, AccessControlSections.Owner | AccessControlSections.Access);
                    sec.SetOwner(sid);
                    sec.SetAccessRuleProtection(true, false);
                    List<FileSystemAccessRule> old = new List<FileSystemAccessRule>();
                    foreach (FileSystemAccessRule r in sec.GetAccessRules(true, false, typeof(SecurityIdentifier))) old.Add(r);
                    foreach (FileSystemAccessRule r in old) sec.RemoveAccessRuleSpecific(r);
                    sec.AddAccessRule(new FileSystemAccessRule(sid, FileSystemRights.FullControl,
                        InheritanceFlags.None, PropagationFlags.None, AccessControlType.Allow));
                    File.SetAccessControl(path, sec);
                }
            }
            catch { }
        }

        private void EnsureExtracted()
        {
            Directory.CreateDirectory(baseDir);
            bool ready = false;
            try
            {
                if (File.Exists(markerPath) && File.Exists(Path.Combine(appDir, "CrossDesk.exe")) && File.Exists(payloadZip))
                {
                    string markerCheck = ReleaseTag + "|" + new FileInfo(payloadZip).Length;
                    ready = string.Equals(File.ReadAllText(markerPath).Trim(), markerCheck, StringComparison.Ordinal);
                }
            }
            catch { ready = false; }
            if (ready) return;

            PostState("starting", "正在解压运行组件，请稍候…");
            KillAppProcesses();
            Thread.Sleep(300);
            using (Stream rs = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
            {
                if (rs == null) throw new Exception("missing_payload");
                using (FileStream fs = new FileStream(payloadZip, FileMode.Create, FileAccess.Write, FileShare.None))
                {
                    rs.CopyTo(fs);
                }
            }
            string markerVal = ReleaseTag + "|" + new FileInfo(payloadZip).Length;
            Directory.CreateDirectory(appDir);
            string prefix = Path.GetFullPath(appDir) + Path.DirectorySeparatorChar;
            using (ZipArchive za = ZipFile.OpenRead(payloadZip))
            {
                foreach (ZipArchiveEntry entry in za.Entries)
                {
                    if (entry.FullName.EndsWith("/", StringComparison.Ordinal))
                    {
                        Directory.CreateDirectory(Path.Combine(appDir, entry.FullName.Replace('/', Path.DirectorySeparatorChar)));
                        continue;
                    }
                    string dest = Path.GetFullPath(Path.Combine(appDir, entry.FullName.Replace('/', Path.DirectorySeparatorChar)));
                    if (!dest.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) throw new Exception("bad_archive");
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    entry.ExtractToFile(dest, true);
                }
            }
            File.WriteAllText(markerPath, markerVal, new UTF8Encoding(false));
        }

        private static bool IsAdministrator()
        {
            try
            {
                using (WindowsIdentity id = WindowsIdentity.GetCurrent())
                {
                    WindowsPrincipal p = new WindowsPrincipal(id);
                    return p.IsInRole(WindowsBuiltInRole.Administrator);
                }
            }
            catch { return false; }
        }

        private static bool IsCertTrusted(X509Certificate2 cert)
        {
            StoreLocation[] locs = new StoreLocation[] { StoreLocation.CurrentUser, StoreLocation.LocalMachine };
            foreach (StoreLocation loc in locs)
            {
                try
                {
                    using (X509Store store = new X509Store(StoreName.Root, loc))
                    {
                        store.Open(OpenFlags.ReadOnly | OpenFlags.OpenExistingOnly);
                        foreach (X509Certificate2 c in store.Certificates)
                        {
                            if (string.Equals(c.Thumbprint, cert.Thumbprint, StringComparison.OrdinalIgnoreCase)) return true;
                        }
                    }
                }
                catch { }
            }
            return false;
        }

        private void EnsureCertTrusted()
        {
            byte[] raw = null;
            try
            {
                string custom = settings != null ? (settings.CertPath ?? "").Trim() : "";
                if (custom.Length > 0 && File.Exists(custom)) raw = File.ReadAllBytes(custom);
            }
            catch { raw = null; }
            if (raw == null)
            {
                using (Stream rs = Assembly.GetExecutingAssembly().GetManifestResourceStream("root.cer"))
                {
                    if (rs == null) return;
                    using (MemoryStream ms = new MemoryStream())
                    {
                        rs.CopyTo(ms);
                        raw = ms.ToArray();
                    }
                }
            }
            X509Certificate2 cert = new X509Certificate2(raw);
            if (IsCertTrusted(cert)) return;

            Directory.CreateDirectory(baseDir);
            File.WriteAllBytes(rootCerPath, raw);
            PostState("starting", "首次运行：请在系统弹窗点“是”信任服务器证书");
            string args = (IsAdministrator() ? "-addstore Root " : "-user -addstore Root ") + "\"" + rootCerPath + "\"";
            ProcessStartInfo psi = new ProcessStartInfo("certutil.exe", args);
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            Process p = Process.Start(psi);
            lock (stateLock) { certProc = p; }
            try
            {
                if (!p.WaitForExit(180000))
                {
                    KillProcessQuiet(p);
                    throw new Exception("cert_failed");
                }
            }
            finally
            {
                lock (stateLock) { certProc = null; }
            }
            Thread.Sleep(300);
            if (!IsCertTrusted(cert)) throw new Exception("cert_not_trusted");
        }

        private void PatchConfig()
        {
            if (!File.Exists(cfgPath)) return;
            string text = File.ReadAllText(cfgPath, Encoding.UTF8);
            Dictionary<string, string> kv = new Dictionary<string, string>();
            kv["slint_backend"] = "winit-software";
            kv["language"] = "10";
            kv["portable_service_prompt_suppressed"] = "true";
            kv["last_presented_release"] = ReleaseTag;
            kv["auto_download_updates"] = "false";
            kv["auto_install_updates"] = "false";
            kv["pause_video_when_minimized"] = "false";
            if (settings != null)
            {
                kv["enable_autostart"] = settings.AutoStart ? "true" : "false";
                kv["keep_awake"] = settings.KeepAwake ? "on" : "off";
                kv["clipboard_sync_enabled"] = settings.ClipboardDetect ? "true" : "false";
                kv["file_transfer_save_path"] = settings.TransferPath ?? "";
                kv["enable_privacy_screen"] = settings.PrivacyScreen ? "true" : "false";
                kv["privacy_local_unlock_allowed"] = settings.PrivacyLocalUnlock ? "true" : "false";
                kv["privacy_black_screen"] = settings.PrivacyBlack ? "true" : "false";
                kv["lock_on_disconnect"] = settings.LockOnDisconnect ? "true" : "false";
                kv["trusted_devices_only"] = settings.TrustedOnly ? "true" : "false";
                kv["enable_srtp"] = settings.EnableSrtp ? "true" : "false";
                kv["mute_local_audio"] = settings.MuteLocalAudio ? "true" : "false";
                kv["enable_turn"] = settings.TurnEnabled ? "true" : "false";
                kv["enable_ip_direct"] = settings.IpDirect ? "true" : "false";
                kv["ip_direct_only"] = settings.IpDirectOnly ? "true" : "false";
                kv["desktop_realtime_rate_control"] = settings.RealtimeRate ? "true" : "false";
                kv["network_proxy_mode"] = settings.ProxyMode.ToString();
                kv["network_proxy_url"] = settings.ProxyUrl ?? "";
                kv["swap_macos_ctrl_cmd"] = settings.MacWin == "Command" ? "true" : "false";
            }
            foreach (KeyValuePair<string, string> pair in kv)
            {
                text = SetIniValue(text, "Settings", pair.Key, pair.Value);
            }
            File.WriteAllText(cfgPath, text, new UTF8Encoding(false));
        }

        private static string SetIniValue(string text, string section, string key, string val)
        {
            List<string> lines = new List<string>(text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n'));
            int sec = -1;
            for (int i = 0; i < lines.Count; i++)
            {
                if (string.Equals(lines[i].Trim(), "[" + section + "]", StringComparison.OrdinalIgnoreCase))
                {
                    sec = i;
                    break;
                }
            }
            if (sec < 0)
            {
                lines.Add("[" + section + "]");
                lines.Add(key + " = " + val);
                return string.Join("\r\n", lines.ToArray());
            }
            int end = lines.Count;
            for (int i = sec + 1; i < lines.Count; i++)
            {
                string tr = lines[i].Trim();
                if (tr.StartsWith("[", StringComparison.Ordinal) && tr.EndsWith("]", StringComparison.Ordinal))
                {
                    end = i;
                    break;
                }
            }
            int idx = -1;
            for (int i = sec + 1; i < end; i++)
            {
                string tr = lines[i].Trim();
                if (tr.StartsWith(key + " =", StringComparison.OrdinalIgnoreCase) || tr.StartsWith(key + "=", StringComparison.OrdinalIgnoreCase))
                {
                    idx = i;
                    break;
                }
            }
            if (idx >= 0) lines[idx] = key + " = " + val;
            else lines.Insert(end, key + " = " + val);
            return string.Join("\r\n", lines.ToArray());
        }

        public static string GeneratePassword()
        {
            const string digits = "23456789";
            const string letters = "ABCDEFGHJKLMNPQRSTUVWXYZ";
            List<char> chars = new List<char>();
            byte[] buf = new byte[6];
            using (RNGCryptoServiceProvider rng = new RNGCryptoServiceProvider())
            {
                rng.GetBytes(buf);
                chars.Add(digits[buf[0] % digits.Length]);
                chars.Add(digits[buf[1] % digits.Length]);
                chars.Add(letters[buf[2] % letters.Length]);
                chars.Add(letters[buf[3] % letters.Length]);
                chars.Add(letters[buf[4] % letters.Length]);
                chars.Add(letters[buf[5] % letters.Length]);
                rng.GetBytes(buf);
                for (int i = chars.Count - 1; i > 0; i--)
                {
                    int j = buf[i] % (i + 1);
                    char t = chars[i];
                    chars[i] = chars[j];
                    chars[j] = t;
                }
            }
            return new string(chars.ToArray());
        }

        private CliResult RunCliWithBusyRetry(string args, string stdin, int timeoutMs)
        {
            CliResult r = null;
            for (int i = 0; i < 6 && !stopping && engineWanted; i++)
            {
                r = RunCli(args, stdin, timeoutMs);
                if (r.Error != "busy") return r;
                Thread.Sleep(400);
            }
            return r ?? new CliResult();
        }

        private CliResult RunCli(string args, string stdin, int timeoutMs)
        {
            CliResult res = new CliResult();
            string exe = Path.Combine(appDir, "CrossDesk.exe");
            if (!File.Exists(exe)) { res.Error = "missing_engine"; return res; }
            ProcessStartInfo psi = new ProcessStartInfo(exe, args);
            psi.WorkingDirectory = appDir;
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardInput = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            Process p = Process.Start(psi);
            lock (stateLock) { currentCli = p; }
            try
            {
                if (stdin != null) p.StandardInput.WriteLine(stdin);
                p.StandardInput.Close();
                bool exited = p.WaitForExit(timeoutMs);
                if (!exited)
                {
                    KillProcessQuiet(p);
                    res.Error = "timeout";
                    return res;
                }
                string so = "";
                string se = "";
                try { so = p.StandardOutput.ReadToEnd(); } catch { }
                try { se = p.StandardError.ReadToEnd(); } catch { }
                string json = "";
                foreach (string line in so.Replace("\r", "").Split('\n'))
                {
                    string tr = line.Trim();
                    if (tr.StartsWith("{", StringComparison.Ordinal) && tr.EndsWith("}", StringComparison.Ordinal)) json = tr;
                }
                res.Json = json;
                if (json.Length == 0) { res.Error = "no_output"; return res; }
                res.Ok = Regex.IsMatch(json, "\"ok\"\\s*:\\s*true");
                if (!res.Ok)
                {
                    res.Error = ExtractString(json, "error");
                    if (res.Error.Length == 0) res.Error = "unknown";
                }
                return res;
            }
            catch (Exception ex)
            {
                res.Error = ex.Message;
                return res;
            }
            finally
            {
                lock (stateLock) { currentCli = null; }
                try { if (!p.HasExited) KillProcessQuiet(p); } catch { }
                p.Dispose();
            }
        }

        private static string ExtractString(string json, string key)
        {
            if (string.IsNullOrEmpty(json)) return "";
            Match m = Regex.Match(json, "\"" + Regex.Escape(key) + "\"\\s*:\\s*\"([^\"]*)\"");
            return m.Success ? m.Groups[1].Value : "";
        }

        private bool StartGuiAndWaitOnline()
        {
            if (guiProc != null)
            {
                KillProcessQuiet(guiProc);
                guiProc = null;
            }
            KillAppProcesses();
            Thread.Sleep(320);
            if (stopping || !engineWanted) return false;
            mainHwnd = IntPtr.Zero;
            engineRevealed = false;
            connectReveal = false;

            string selfPrefix = Path.GetFullPath(appDir) + Path.DirectorySeparatorChar;
            foreach (Process other in Process.GetProcessesByName("CrossDesk"))
            {
                try
                {
                    string opath = null;
                    try { opath = other.MainModule.FileName; } catch { }
                    if (opath != null && !Path.GetFullPath(opath).StartsWith(selfPrefix, StringComparison.OrdinalIgnoreCase))
                        throw new Exception("engine_conflict");
                }
                catch (Exception ex)
                {
                    if (ex.Message == "engine_conflict") throw;
                }
            }

            ProcessStartInfo psi = new ProcessStartInfo(Path.Combine(appDir, "CrossDesk.exe"));
            psi.WorkingDirectory = appDir;
            psi.UseShellExecute = false;
            psi.WindowStyle = ProcessWindowStyle.Hidden;
            guiProc = Process.Start(psi);

            timeBeginPeriod(1);
            try
            {
            Stopwatch foundWatch = null;
            for (int i = 0; i < 6000 && !stopping && engineWanted; i++)
            {
                if (guiProc.HasExited) return false;
                if (mainHwnd == IntPtr.Zero)
                {
                    IntPtr h = FindMainWindow(guiProc.Id);
                    if (h != IntPtr.Zero)
                    {
                        mainHwnd = h;
                        foundWatch = Stopwatch.StartNew();
                        EnsureStealth(h, false);
                    }
                }
                else
                {
                    bool show = foundWatch == null || foundWatch.ElapsedMilliseconds >= 320;
                    EnsureStealth(mainHwnd, show);
                }
                if (foundWatch != null && foundWatch.ElapsedMilliseconds >= 1400) break;
                Thread.Sleep(1);
            }
            for (int i = 0; i < 12 && !stopping && engineWanted; i++)
            {
                HideCrossDeskMain(guiProc.Id);
                if (mainHwnd != IntPtr.Zero) EnsureStealth(mainHwnd);
                Thread.Sleep(12);
            }
            }
            finally { timeEndPeriod(1); }
            if (stopping || !engineWanted) return false;

            for (int i = 0; i < 32 && !stopping && engineWanted; i++)
            {
                if (guiProc == null || guiProc.HasExited) return false;
                HideCrossDeskMain(guiProc.Id);
                CliResult r = RunCliWithBusyRetry("--device-status", null, 8000);
                if (r.Ok && r.Json.IndexOf("\"online\":true", StringComparison.Ordinal) >= 0)
                {
                    if (mainHwnd == IntPtr.Zero) mainHwnd = FindMainWindow(guiProc.Id);
                    EngineUi.DismissRepairPrompt(mainHwnd);
                    HideCrossDeskMain(guiProc.Id);
                    return true;
                }
                Thread.Sleep(420);
            }
            return false;
        }

        private static void KillProcessQuiet(Process p)
        {
            if (p == null) return;
            try
            {
                if (!p.HasExited)
                {
                    p.Kill();
                    p.WaitForExit(1500);
                }
            }
            catch { }
        }

        private static void KillCrossDeskProcesses()
        {
            foreach (Process p in Process.GetProcesses())
            {
                try
                {
                    if (p.Id == Process.GetCurrentProcess().Id) continue;
                    if (p.ProcessName.Equals("CrossDesk", StringComparison.OrdinalIgnoreCase))
                    {
                        p.Kill();
                        p.WaitForExit(2000);
                    }
                }
                catch { }
            }
        }

        private void KillAppProcesses()
        {
            string prefix = Path.GetFullPath(appDir) + Path.DirectorySeparatorChar;
            foreach (Process p in Process.GetProcesses())
            {
                try
                {
                    if (p.Id == Process.GetCurrentProcess().Id) continue;
                    string n = p.ProcessName.ToLowerInvariant();
                    if (n == "crossdesk" || n.StartsWith("crossdesk_"))
                    {
                        string path = null;
                        try { path = p.MainModule.FileName; } catch { }
                        if (path != null && Path.GetFullPath(path).StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                        {
                            p.Kill();
                            p.WaitForExit(1200);
                        }
                    }
                }
                catch { }
            }
        }

        [StructLayout(LayoutKind.Explicit, Size = 976)]
        private struct NOTIFYICONDATAW
        {
            [FieldOffset(0)] public int cbSize;
            [FieldOffset(8)] public IntPtr hWnd;
            [FieldOffset(16)] public uint uID;
        }
        [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
        private static extern bool Shell_NotifyIconW(uint dwMessage, ref NOTIFYICONDATAW lpData);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
        [DllImport("user32.dll")]
        private static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);
        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
        [DllImport("winmm.dll")]
        private static extern uint timeBeginPeriod(uint uMilliseconds);
        [DllImport("winmm.dll")]
        private static extern uint timeEndPeriod(uint uMilliseconds);
        [DllImport("user32.dll")]
        private static extern bool SetLayeredWindowAttributes(IntPtr hwnd, uint crKey, byte bAlpha, uint dwFlags);
        [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")]
        private static extern IntPtr GetWindowLongPtr(IntPtr hWnd, int nIndex);
        [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")]
        private static extern IntPtr SetWindowLongPtr(IntPtr hWnd, int nIndex, IntPtr dwNewLong);
        private const int GWL_EXSTYLE = -20;
        private const long WS_EX_TRANSPARENT = 0x00000020L;
        private const long WS_EX_TOOLWINDOW = 0x00000080L;
        private const long WS_EX_APPWINDOW = 0x00040000L;
        private const long WS_EX_LAYERED = 0x00080000L;
        private const long WS_EX_NOACTIVATE = 0x08000000L;
        private const uint LWA_ALPHA = 0x00000002;
        private const int SW_SHOWNOACTIVATE = 4;
        private const uint SWP_NOSIZE = 0x0001;
        private const uint SWP_NOMOVE = 0x0002;
        private const uint SWP_NOZORDER = 0x0004;
        private const uint SWP_NOACTIVATE = 0x0010;
        private const uint SWP_FRAMECHANGED = 0x0020;
        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);
        [DllImport("user32.dll")]
        private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
        private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
        [StructLayout(LayoutKind.Sequential)]
        private struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
        [DllImport("user32.dll")]
        private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    }
}




