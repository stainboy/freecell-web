# 在真正的 Windows 上用原版 cards.dll 画牌，把像素存成文件，供和转译版逐像素比较（见 docs/实验记录.md 实验 5）。
# 必须用 32 位 PowerShell 运行（cards.dll 是 32 位的）：
#   C:\Windows\SysWOW64\WindowsPowerShell\v1.0\powershell.exe -ExecutionPolicy Bypass -File cardsample.ps1 <cards.dll 所在目录> <输出目录>
param([string]$dllDir, [string]$outDir)
Add-Type -TypeDefinition @"
using System; using System.IO; using System.Runtime.InteropServices;
public static class CardSample {
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibraryW(string p);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    [DllImport("gdi32")] static extern IntPtr CreateCompatibleDC(IntPtr h);
    [DllImport("gdi32")] static extern IntPtr CreateDIBSection(IntPtr hdc, byte[] bmi, uint usage, out IntPtr bits, IntPtr sec, uint off);
    [DllImport("gdi32")] static extern IntPtr SelectObject(IntPtr hdc, IntPtr o);
    [DllImport("gdi32")] static extern bool PatBlt(IntPtr hdc, int x, int y, int w, int h, uint rop);
    [DllImport("gdi32")] static extern IntPtr CreateSolidBrush(uint c);
    [DllImport("gdi32")] static extern bool GdiFlush();
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int InitFn(out int dx, out int dy);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int DrawExtFn(IntPtr hdc, int x, int y, int dx, int dy, int cd, int mode, uint rgb);
    public static string Run(string dll, string outDir) {
        IntPtr m = LoadLibraryW(dll); if (m == IntPtr.Zero) return "LoadLibrary failed " + Marshal.GetLastWin32Error();
        InitFn init = (InitFn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(m, "cdtInit"), typeof(InitFn));
        DrawExtFn draw = (DrawExtFn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(m, "cdtDrawExt"), typeof(DrawExtFn));
        int dx, dy; init(out dx, out dy);
        int W = 13 * 80, H = 5 * 104;
        string log = "card size " + dx + "x" + dy + "\n";
        // 每种模式一张图：52 张牌面排成 4 行 13 列，第 5 行是 13 个牌背/特殊图案（53..65）。底色先填成深绿（空当接龙的桌面色）。
        // 模式：0 牌面 1 牌背 2 反色（选中） 3 幽灵 4 擦除 5 6 7
        for (int mode = 0; mode <= 7; mode++) {
            byte[] bmi = new byte[40]; BitConverter.GetBytes(40).CopyTo(bmi, 0); BitConverter.GetBytes(W).CopyTo(bmi, 4); BitConverter.GetBytes(-H).CopyTo(bmi, 8);
            bmi[12] = 1; bmi[14] = 32;
            IntPtr bits; IntPtr hdc = CreateCompatibleDC(IntPtr.Zero); IntPtr bmp = CreateDIBSection(hdc, bmi, 0, out bits, IntPtr.Zero, 0);
            SelectObject(hdc, bmp); IntPtr br = CreateSolidBrush(0x007f00); SelectObject(hdc, br); PatBlt(hdc, 0, 0, W, H, 0x00F00021);
            for (int cd = 0; cd < 65; cd++) {
                int col = cd % 13, row = cd / 13, id = cd;
                if (mode == 1 || cd >= 52) { if (cd >= 52) id = cd + 1; else id = 54 + col; }   // 牌背的编号是 54..65
                int r = draw(hdc, col * 80 + 4, row * 104 + 4, dx, dy, id, (cd >= 52 && mode != 1) ? 1 : mode, 0xFF);
                if (r == 0) log += "mode " + mode + " card " + id + " failed\n";
            }
            GdiFlush();
            byte[] px = new byte[W * H * 4]; Marshal.Copy(bits, px, 0, px.Length);
            File.WriteAllBytes(Path.Combine(outDir, "mode" + mode + ".bgra"), px);
        }
        return log + "ok " + W + "x" + H;
    }
}
"@
[CardSample]::Run((Join-Path $dllDir "cards.dll"), $outDir)
