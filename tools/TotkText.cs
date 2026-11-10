using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public static class TotkText {
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibraryW(string p);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern IntPtr ZSTD_createDCtx();
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern UIntPtr ZSTD_freeDCtx(IntPtr c);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern ulong ZSTD_getFrameContentSize(byte[] src, UIntPtr n);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern uint ZSTD_getDictID_fromFrame(byte[] src, UIntPtr n);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern uint ZSTD_getDictID_fromDict(byte[] d, UIntPtr n);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern UIntPtr ZSTD_decompress_usingDict(IntPtr c, byte[] dst, UIntPtr dn, byte[] src, UIntPtr sn, byte[] dict, UIntPtr dictn);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern uint ZSTD_isError(UIntPtr r);
    [DllImport("libzstd.dll", CallingConvention = CallingConvention.Cdecl)] static extern IntPtr ZSTD_getErrorName(UIntPtr r);

    static Dictionary<uint, byte[]> dicts = new Dictionary<uint, byte[]>();

    // Loads libzstd.dll: the given path, else TOTK_ZSTD_DLL, else Git for Windows' copy (64- or 32-bit Program Files),
    // else whatever "libzstd.dll" the system finds on PATH.
    public static void Init(string zstdDll) {
        string pf = Environment.GetEnvironmentVariable("ProgramFiles") ?? @"C:\Program Files";
        string pf86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)") ?? @"C:\Program Files (x86)";
        string[] tries = { zstdDll, Environment.GetEnvironmentVariable("TOTK_ZSTD_DLL"),
                           System.IO.Path.Combine(pf, @"Git\mingw64\bin\libzstd.dll"), System.IO.Path.Combine(pf86, @"Git\mingw64\bin\libzstd.dll") };
        foreach (string t in tries)
            if (!string.IsNullOrEmpty(t) && System.IO.File.Exists(t) && LoadLibraryW(t) != IntPtr.Zero) return;
        if (LoadLibraryW("libzstd.dll") != IntPtr.Zero) return;
        throw new Exception("libzstd.dll not found. The release download (TotK-Mod-Menu-<version>.zip under Assets on the " +
                            "Releases page, not \"Source code\") has it in tools\\. Building from source: install Git for " +
                            "Windows, or set TOTK_ZSTD_DLL to a 64-bit libzstd.dll");
    }

    public static byte[] Zstd(byte[] src) {
        ulong size = ZSTD_getFrameContentSize(src, (UIntPtr)src.Length);
        if (size >= 0xFFFFFFFFFFFFFFFEUL) throw new Exception("unknown content size");
        uint id = ZSTD_getDictID_fromFrame(src, (UIntPtr)src.Length);
        byte[] dict = null;
        if (id != 0 && !dicts.TryGetValue(id, out dict)) throw new Exception("missing dict " + id);
        var dst = new byte[size];
        var c = ZSTD_createDCtx();
        try {
            var r = ZSTD_decompress_usingDict(c, dst, (UIntPtr)dst.Length, src, (UIntPtr)src.Length, dict, (UIntPtr)(dict == null ? 0 : dict.Length));
            if (ZSTD_isError(r) != 0) throw new Exception("zstd: " + Marshal.PtrToStringAnsi(ZSTD_getErrorName(r)));
        } finally { ZSTD_freeDCtx(c); }
        return dst;
    }

    public static byte[] ReadRomfs(string bin, long off, int size) {
        using (var f = File.OpenRead(bin)) {
            f.Seek(off, SeekOrigin.Begin);
            var b = new byte[size]; int n = 0;
            while (n < size) { int k = f.Read(b, n, size - n); if (k <= 0) throw new EndOfStreamException(); n += k; }
            return b;
        }
    }

    static ushort U16(byte[] b, int o) { return BitConverter.ToUInt16(b, o); }
    static uint U32(byte[] b, int o) { return BitConverter.ToUInt32(b, o); }

    public static Dictionary<string, byte[]> Sarc(byte[] b) {
        if (Encoding.ASCII.GetString(b, 0, 4) != "SARC" || U16(b, 6) != 0xFEFF) throw new Exception("not LE SARC");
        int dataOff = (int)U32(b, 0x0C);
        int sfat = U16(b, 4);
        int count = U16(b, sfat + 6);
        int nodes = sfat + U16(b, sfat + 4);
        int sfnt = nodes + count * 16;
        int names = sfnt + U16(b, sfnt + 4);
        var res = new Dictionary<string, byte[]>();
        for (int i = 0; i < count; i++) {
            int n = nodes + i * 16;
            uint attr = U32(b, n + 4);
            int s = (int)U32(b, n + 8), e = (int)U32(b, n + 12);
            string name = "#" + i;
            if ((attr >> 24) != 0) {
                int p = names + (int)(attr & 0xFFFFFF) * 4, q = p;
                while (b[q] != 0) q++;
                name = Encoding.UTF8.GetString(b, p, q - p);
            }
            var d = new byte[e - s];
            Buffer.BlockCopy(b, dataOff + s, d, 0, d.Length);
            res[name] = d;
        }
        return res;
    }

    public static void LoadDicts(byte[] zsdicPackZs) {
        foreach (var kv in Sarc(Zstd(zsdicPackZs))) {
            uint id = ZSTD_getDictID_fromDict(kv.Value, (UIntPtr)kv.Value.Length);
            dicts[id] = kv.Value;
        }
    }

    // MSBT -> label => text (UTF-16 LE only), control tags dropped.
    public static Dictionary<string, string> Msbt(byte[] b) {
        if (Encoding.ASCII.GetString(b, 0, 8) != "MsgStdBn") throw new Exception("not MSBT");
        if (b[0x0C] != 1) throw new Exception("not UTF-16");
        int secs = U16(b, 0x0E);
        int p = 0x20;
        var labels = new Dictionary<int, string>();
        var texts = new List<string>();
        for (int s = 0; s < secs; s++) {
            string magic = Encoding.ASCII.GetString(b, p, 4);
            int size = (int)U32(b, p + 4);
            int d = p + 0x10;
            if (magic == "LBL1") {
                int groups = (int)U32(b, d);
                for (int g = 0; g < groups; g++) {
                    int cnt = (int)U32(b, d + 4 + g * 8), off = (int)U32(b, d + 8 + g * 8);
                    int q = d + off;
                    for (int i = 0; i < cnt; i++) {
                        int len = b[q];
                        string lbl = Encoding.ASCII.GetString(b, q + 1, len);
                        labels[(int)U32(b, q + 1 + len)] = lbl;
                        q += 1 + len + 4;
                    }
                }
            } else if (magic == "TXT2") {
                int cnt = (int)U32(b, d);
                for (int i = 0; i < cnt; i++) {
                    int q = d + (int)U32(b, d + 4 + i * 4);
                    int end = i + 1 < cnt ? d + (int)U32(b, d + 8 + i * 4) : d + size;
                    var sb = new StringBuilder();
                    while (q + 1 < end) {
                        ushort ch = U16(b, q); q += 2;
                        if (ch == 0) break;
                        if (ch == 0x0E) { int ps = U16(b, q + 4); q += 6 + ps; continue; }
                        if (ch == 0x0F) { q += 4; continue; }
                        sb.Append((char)ch);
                    }
                    texts.Add(sb.ToString());
                }
            }
            p = d + size; p = (p + 15) & ~15;
        }
        var res = new Dictionary<string, string>();
        foreach (var kv in labels) if (kv.Key < texts.Count) res[kv.Value] = texts[kv.Key];
        return res;
    }
}
