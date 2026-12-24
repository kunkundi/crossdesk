using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace CrossDeskUU
{
    internal static class Program
    {
        [DllImport("user32.dll")]
        private static extern bool SetProcessDPIAware();
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
        [DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr hWnd);
        [DllImport("user32.dll")]
        private static extern bool PostMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

        private static Mutex mutex;

        [STAThread]
        private static void Main(string[] args)
        {
            SetProcessDPIAware();
            if (args != null && args.Length >= 3 && args[0] == "--apply-update")
            {
                ApplyUpdate(args[1], args[2]);
                return;
            }
            bool createdNew;
            mutex = new Mutex(true, "Local\\CrossDeskUUClientUI", out createdNew);
            if (!createdNew)
            {
                IntPtr h = FindWindow(null, "CrossDesk 远程");
                if (h != IntPtr.Zero)
                {
                    PostMessage(h, 0x8001, IntPtr.Zero, IntPtr.Zero);
                    ShowWindow(h, 5);
                    SetForegroundWindow(h);
                }
                return;
            }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MainForm());
        }

        private static void ApplyUpdate(string targetPath, string oldPidText)
        {
            try
            {
                int oldPid;
                if (int.TryParse(oldPidText, out oldPid))
                {
                    try
                    {
                        Process old = Process.GetProcessById(oldPid);
                        if (old != null) old.WaitForExit(12000);
                    }
                    catch { }
                }
                Thread.Sleep(500);
                string src = Process.GetCurrentProcess().MainModule.FileName;
                for (int i = 0; i < 30; i++)
                {
                    try
                    {
                        File.Copy(src, targetPath, true);
                        break;
                    }
                    catch { Thread.Sleep(400); }
                }
                try
                {
                    ProcessStartInfo psi = new ProcessStartInfo(targetPath);
                    psi.WorkingDirectory = Path.GetDirectoryName(targetPath);
                    psi.UseShellExecute = true;
                    Process.Start(psi);
                }
                catch { }
            }
            catch { }
            try { Thread.Sleep(500); } catch { }
        }
    }
}
