using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Automation;

namespace CrossDeskUU
{
    internal static class EngineUi
    {
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
        [DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);
        [DllImport("user32.dll")]
        private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
        private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

        private static readonly string[] ErrorWords = new string[]
        {
            "设备离线", "设备不存在", "连接失败", "无法连接", "密码错误", "验证码错误",
            "连接超时", "连接已超时", "对方拒绝", "版本不兼容", "设备不在线", "网络异常", "网络错误",
            "Device offline", "Device Offline"
        };

        private static string N(AutomationElement el)
        {
            try { return el.Current.Name ?? ""; }
            catch { return ""; }
        }

        private static bool Supported(AutomationElement el, AutomationPattern pattern)
        {
            try
            {
                object obj;
                return el.TryGetCurrentPattern(pattern, out obj);
            }
            catch { return false; }
        }

        private static bool Invoke(AutomationElement el)
        {
            if (el == null) return false;
            try
            {
                object obj;
                if (!el.TryGetCurrentPattern(InvokePattern.Pattern, out obj)) return false;
                ((InvokePattern)obj).Invoke();
                return true;
            }
            catch { return false; }
        }

        private static bool SetValue(AutomationElement el, string val)
        {
            if (el == null) return false;
            try
            {
                object obj;
                if (!el.TryGetCurrentPattern(ValuePattern.Pattern, out obj)) return false;
                ((ValuePattern)obj).SetValue(val);
                return true;
            }
            catch { return false; }
        }

        private static AutomationElementCollection FindAll(AutomationElement root, ControlType type)
        {
            try
            {
                return root.FindAll(TreeScope.Descendants, new PropertyCondition(AutomationElement.ControlTypeProperty, type));
            }
            catch { return null; }
        }

        private static AutomationElement FindButton(AutomationElement root, string name)
        {
            AutomationElementCollection col = FindAll(root, ControlType.Button);
            if (col == null) return null;
            for (int i = 0; i < col.Count; i++)
            {
                if (string.Equals(N(col[i]), name, StringComparison.Ordinal)) return col[i];
            }
            return null;
        }

        private static AutomationElement FindMainConnectButton(AutomationElement root)
        {
            AutomationElementCollection col = FindAll(root, ControlType.Button);
            if (col == null) return null;
            AutomationElement best = null;
            double bestWidth = 0;
            for (int i = 0; i < col.Count; i++)
            {
                AutomationElement b = col[i];
                if (!string.Equals(N(b), "连接", StringComparison.Ordinal)) continue;
                System.Windows.Rect br;
                try { br = b.Current.BoundingRectangle; } catch { continue; }
                if (br.IsEmpty || br.Width <= 0) continue;
                if (br.Width > bestWidth)
                {
                    bestWidth = br.Width;
                    best = b;
                }
            }
            return best != null ? best : FindButton(root, "连接");
        }

        private static AutomationElement FindEdit(AutomationElement root, string name)
        {
            AutomationElementCollection col = FindAll(root, ControlType.Edit);
            if (col == null) return null;
            for (int i = 0; i < col.Count; i++)
            {
                if (string.Equals(N(col[i]), name, StringComparison.Ordinal)) return col[i];
            }
            return null;
        }

        private static bool HasText(AutomationElement root, string[] words, out string hit)
        {
            hit = "";
            AutomationElementCollection col = FindAll(root, ControlType.Text);
            if (col == null) return false;
            for (int i = 0; i < col.Count; i++)
            {
                string t = N(col[i]);
                if (string.IsNullOrEmpty(t)) continue;
                for (int j = 0; j < words.Length; j++)
                {
                    if (t.IndexOf(words[j], StringComparison.OrdinalIgnoreCase) >= 0)
                    {
                        hit = t;
                        return true;
                    }
                }
            }
            return false;
        }

        private static bool HasErrorDialog(AutomationElement root, out string hit)
        {
            hit = "";
            // Only treat an error as genuine when a confirmation button is present
            // (an error popup/dialog). This avoids matching recent-connection cards
            // that display the short word "离线" for unrelated devices.
            AutomationElement confirm = FindButton(root, "确认");
            if (confirm == null) confirm = FindButton(root, "确定");
            if (confirm == null) return false;
            return HasText(root, ErrorWords, out hit);
        }

        public static void DismissRepairPrompt(IntPtr hwnd)
        {
            if (hwnd == IntPtr.Zero) return;
            try
            {
                AutomationElement root = AutomationElement.FromHandle(hwnd);
                if (root == null) return;
                string hit;
                if (HasText(root, new string[] { "修复 CrossDesk 服务" }, out hit))
                {
                    AutomationElement cancel = FindButton(root, "取消");
                    if (cancel != null) Invoke(cancel);
                }
            }
            catch { }
        }

        private static bool EnsureIdMode(AutomationElement root, int timeoutMs)
        {
            int deadline = Environment.TickCount + timeoutMs;
            bool clicked = false;
            while (Environment.TickCount < deadline)
            {
                if (DismissIfPrompt(root)) { }
                AutomationElement edit = FindEdit(root, "对端 ID");
                if (edit != null) return true;
                if (!clicked)
                {
                    AutomationElement mode = FindButton(root, "IP 连接模式");
                    if (mode == null) mode = FindButton(root, "ID 连接模式");
                    if (mode != null)
                    {
                        Invoke(mode);
                        clicked = true;
                    }
                }
                Thread.Sleep(300);
            }
            return false;
        }

        private static bool DismissIfPrompt(AutomationElement root)
        {
            AutomationElement cancel = FindButton(root, "取消");
            if (cancel != null)
            {
                string hit;
                if (HasText(root, new string[] { "修复 CrossDesk 服务" }, out hit))
                {
                    Invoke(cancel);
                    Thread.Sleep(350);
                    return true;
                }
            }
            return false;
        }

        private static int CountVisibleTopWindows(int pid)
        {
            int count = 0;
            EnumWindows(delegate(IntPtr h, IntPtr l)
            {
                uint p;
                GetWindowThreadProcessId(h, out p);
                if ((int)p == pid && IsWindowVisible(h))
                {
                    StringBuilder sb = new StringBuilder(256);
                    GetWindowText(h, sb, 256);
                    string t = sb.ToString();
                    if (t.Length > 0 && t != "CrossDesk" && t != "CrossDesk 桌面墙" && t != "Program Manager")
                    {
                        count++;
                    }
                }
                return true;
            }, IntPtr.Zero);
            return count;
        }

        private static string MapError(string text)
        {
            if (text.IndexOf("离线", StringComparison.Ordinal) >= 0 || text.IndexOf("不在线", StringComparison.Ordinal) >= 0 || text.IndexOf("offline", StringComparison.OrdinalIgnoreCase) >= 0)
                return "对方设备不在线，请确认对方已打开协助";
            if (text.IndexOf("不存在", StringComparison.Ordinal) >= 0)
                return "未找到该设备，请检查设备 ID";
            if (text.IndexOf("密码", StringComparison.Ordinal) >= 0 || text.IndexOf("验证码", StringComparison.Ordinal) >= 0)
                return "验证码不正确，请核对后重试";
            if (text.IndexOf("超时", StringComparison.Ordinal) >= 0)
                return "连接超时，请检查网络或设备状态";
            if (text.IndexOf("拒绝", StringComparison.Ordinal) >= 0)
                return "对方拒绝了本次协助";
            if (text.Length > 30) text = text.Substring(0, 30);
            return "连接失败：" + (text.Length > 0 ? text : "未知错误");
        }

        private static AutomationElement FindDialogConfirm(AutomationElement root, AutomationElement win)
        {
            AutomationElement ok = FindButton(root, "确定");
            if (ok != null) return ok;
            ok = FindButton(root, "确认");
            if (ok != null) return ok;
            return null;
        }

        // Returns empty string on success; otherwise a user-friendly error.
        public static string Connect(IntPtr hwnd, string peerId, string password, int timeoutMs)
        {
            if (hwnd == IntPtr.Zero) return "远程引擎尚未就绪，请稍候重试";
            try
            {
                AutomationElement root = AutomationElement.FromHandle(hwnd);
                if (root == null) return "无法访问远程引擎界面";
                DismissIfPrompt(root);

                if (!EnsureIdMode(root, 5000)) return "远程引擎未处于 ID 连接模式";

                AutomationElement peerEdit = FindEdit(root, "对端 ID");
                if (peerEdit == null) return "未找到远程设备 ID 输入框";
                if (!SetValue(peerEdit, peerId))
                {
                    try
                    {
                        peerEdit.SetFocus();
                        Thread.Sleep(120);
                    }
                    catch { }
                    if (!SetValue(peerEdit, peerId)) return "无法填写远端设备 ID";
                }

                AutomationElement connectBtn = FindMainConnectButton(root);
                if (connectBtn == null) return "未找到连接按钮";
                Invoke(connectBtn);

                int pid = GetPid(hwnd);
                int baseVisible = CountVisibleTopWindows(pid);
                bool passwordSubmitted = false;
                int deadline = Environment.TickCount + timeoutMs;
                int successWaitDeadline = 0;

                while (Environment.TickCount < deadline)
                {
                    Thread.Sleep(250);
                    DismissIfPrompt(root);

                    // 1) error dialog from CrossDesk
                    string hit;
                    if (HasErrorDialog(root, out hit))
                    {
                        AutomationElement confirm = FindButton(root, "确认");
                        if (confirm == null) confirm = FindButton(root, "确定");
                        if (confirm != null)
                        {
                            Invoke(confirm);
                            Thread.Sleep(250);
                        }
                        return MapError(hit);
                    }

                    // 2) password prompt: an extra edit box next to the peer ID box
                    if (!passwordSubmitted)
                    {
                        AutomationElementCollection edits = FindAll(root, ControlType.Edit);
                        AutomationElement pwdEdit = null;
                        AutomationElement fallbackEdit = null;
                        if (edits != null)
                        {
                            for (int i = 0; i < edits.Count; i++)
                            {
                                AutomationElement e = edits[i];
                                string n = N(e);
                                if (n == "对端 ID" || n == "远端 IP 或域名") continue;
                                bool off = false;
                                try { off = e.Current.IsOffscreen; } catch { continue; }
                                if (!off) { pwdEdit = e; break; }
                                if (fallbackEdit == null) fallbackEdit = e;
                            }
                        }
                        if (pwdEdit == null) pwdEdit = fallbackEdit;
                        if (pwdEdit != null)
                        {
                            bool set = SetValue(pwdEdit, password);
                            if (!set)
                            {
                                try { pwdEdit.SetFocus(); Thread.Sleep(120); } catch { }
                                set = SetValue(pwdEdit, password);
                            }
                            if (set)
                            {
                                AutomationElement ok = FindButton(root, "确定");
                                if (ok == null) ok = FindButton(root, "确认");
                                if (ok == null) ok = FindDialogPrimaryConnect(root);
                                if (ok != null)
                                {
                                    Invoke(ok);
                                    passwordSubmitted = true;
                                    successWaitDeadline = Environment.TickCount + 9000;
                                }
                            }
                        }
                    }
                    else
                    {
                        // 3) password submitted: wait for error or a new session window
                        if (CountVisibleTopWindows(pid) > baseVisible)
                        {
                            return "";
                        }
                        if (Environment.TickCount > successWaitDeadline)
                        {
                            // no error shown in time; CrossDesk is establishing the session
                            return "";
                        }
                    }
                }

                if (!passwordSubmitted)
                {
                    // One last check for error text
                    string hit2;
                    if (HasErrorDialog(root, out hit2))
                    {
                        AutomationElement confirm = FindButton(root, "确定");
                        if (confirm != null) Invoke(confirm);
                        return MapError(hit2);
                    }
                    return "连接超时，请确认对方在线后重试";
                }
                return "";
            }
            catch (Exception ex)
            {
                return "连接失败：" + ex.Message;
            }
        }

        private static AutomationElement FindDialogPrimaryConnect(AutomationElement root)
        {
            AutomationElementCollection buttons = FindAll(root, ControlType.Button);
            if (buttons == null) return null;
            System.Windows.Rect wr;
            try { wr = root.Current.BoundingRectangle; }
            catch { return null; }
            if (wr.Width <= 0 || wr.Height <= 0) return null;
            double cx = wr.Left + wr.Width / 2.0;
            AutomationElement best = null;
            double bestDist = double.MaxValue;
            for (int i = 0; i < buttons.Count; i++)
            {
                AutomationElement b = buttons[i];
                if (N(b) != "连接" && N(b) != "开始远控") continue;
                try
                {
                    System.Windows.Rect br = b.Current.BoundingRectangle;
                    if (br.IsEmpty) continue;
                    double dist = Math.Abs((br.Left + br.Width / 2.0) - cx);
                    if (dist < bestDist)
                    {
                        bestDist = dist;
                        best = b;
                    }
                }
                catch { }
            }
            return best;
        }

        private static int GetPid(IntPtr hwnd)
        {
            uint pid;
            GetWindowThreadProcessId(hwnd, out pid);
            return (int)pid;
        }

        public static void RevealWindow(IntPtr hwnd)
        {
            if (hwnd == IntPtr.Zero) return;
            try
            {
                ShowWindow(hwnd, 5);
                SetForegroundWindow(hwnd);
            }
            catch { }
        }

        public static void HideWindow(IntPtr hwnd)
        {
            if (hwnd == IntPtr.Zero) return;
            try { ShowWindow(hwnd, 0); } catch { }
        }
    }
}

