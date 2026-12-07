# 在真正的 Windows 上运行原版 空当接龙.exe，用“选局”发指定的局，然后直接读它进程内存里的牌面数组（0x01007500，int[9][21]）。
# 同时用系统的 msvcrt.dll 跑一遍 srand/rand，核对我们宿主层里的随机数实现。
#   powershell -ExecutionPolicy Bypass -File dealsample.ps1 <freecell.exe 路径> <局号,局号,...>
param([string]$exe, [string]$seeds)
Add-Type -TypeDefinition @"
using System; using System.Text; using System.Diagnostics; using System.Threading; using System.Runtime.InteropServices;
public static class DealSample {
    [DllImport("user32")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32")] static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32")] static extern bool SetDlgItemInt(IntPtr h, int id, uint v, bool s);
    [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32")] static extern IntPtr GetDlgItem(IntPtr h, int id);
    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32")] static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("kernel32")] static extern IntPtr OpenProcess(uint acc, bool inh, uint pid);
    [DllImport("kernel32")] static extern bool ReadProcessMemory(IntPtr p, IntPtr addr, byte[] buf, int n, out int got);
    [DllImport("msvcrt", CallingConvention = CallingConvention.Cdecl)] static extern void srand(uint s);
    [DllImport("msvcrt", CallingConvention = CallingConvention.Cdecl)] static extern int rand();
    static IntPtr Find(uint pid, string cls, bool wantDialog) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            uint p; GetWindowThreadProcessId(h, out p); if (p != pid) return true;
            StringBuilder c = new StringBuilder(64); GetClassNameW(h, c, 64);
            if ((c.ToString() == "#32770") == wantDialog) { found = h; return false; }
            return true; }, IntPtr.Zero);
        return found;
    }
    public static string Run(string exe, string seeds) {
        StringBuilder log = new StringBuilder();
        foreach (string s in seeds.Split(',')) {                            // 每一局起一个新进程：省得处理“是否放弃本局”的确认框
            uint seed = uint.Parse(s);
            Process pr = Process.Start(exe); Thread.Sleep(1200);
            uint pid = (uint)pr.Id; IntPtr main = Find(pid, "", false);
            if (main == IntPtr.Zero) { pr.Kill(); return log + "main window not found"; }
            IntPtr hp = OpenProcess(0x10, false, pid);
            PostMessageW(main, 0x111, (IntPtr)103, IntPtr.Zero);            // 菜单命令“选局”
            IntPtr dlg = IntPtr.Zero; for (int k = 0; k < 50 && dlg == IntPtr.Zero; k++) { Thread.Sleep(100); dlg = Find(pid, "", true); }
            if (dlg == IntPtr.Zero) { pr.Kill(); return log + "dialog not found"; }
            Thread.Sleep(400);                                              // 等对话框过程把它自己的随机局号填完
            SetDlgItemInt(dlg, 203, seed, false);
            PostMessageW(dlg, 0x111, (IntPtr)1, GetDlgItem(dlg, 1));         // 点“确定”
            Thread.Sleep(600);
            byte[] buf = new byte[189 * 4]; int got; ReadProcessMemory(hp, (IntPtr)0x01007500, buf, buf.Length, out got);
            StringBuilder t = new StringBuilder(128); GetWindowTextW(main, t, 128);
            log.Append("deal " + seed + " [" + t + "]");
            for (int i = 0; i < 189; i++) log.Append(" " + BitConverter.ToInt32(buf, 4 * i));
            log.Append("\n");
            srand(seed); log.Append("rand " + seed); for (int i = 0; i < 52; i++) log.Append(" " + rand()); log.Append("\n");
            try { pr.Kill(); } catch (Exception) { }
        }
        return log.ToString();
    }
}
"@
[DealSample]::Run($exe, $seeds)
