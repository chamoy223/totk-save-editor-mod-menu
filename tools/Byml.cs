using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

// Minimal BYML (v2-v7, either byte order) reader that converts a document to JSON text.
public static class Byml {
    static byte[] b;
    static bool be;
    static List<string> keys, strs;

    static byte[] Raw(int o, int n) { var r = new byte[n]; Buffer.BlockCopy(b, o, r, 0, n); if (be) Array.Reverse(r); return r; }
    static uint U32(int o) { return BitConverter.ToUInt32(Raw(o, 4), 0); }
    static int U24(int o) { return be ? b[o] << 16 | b[o + 1] << 8 | b[o + 2] : b[o] | b[o + 1] << 8 | b[o + 2] << 16; }

    static List<string> Table(int off) {
        var res = new List<string>();
        if (off == 0) return res;
        if (b[off] != 0xC2) throw new Exception("bad string table");
        int n = U24(off + 1);
        for (int i = 0; i < n; i++) {
            int s = off + (int)U32(off + 4 + i * 4), e = s;
            while (b[e] != 0) e++;
            res.Add(Encoding.UTF8.GetString(b, s, e - s));
        }
        return res;
    }

    public static string ToJson(byte[] data) {
        b = data;
        if (b[0] == (byte)'Y' && b[1] == (byte)'B') be = false;
        else if (b[0] == (byte)'B' && b[1] == (byte)'Y') be = true;
        else throw new Exception("not BYML");
        keys = Table((int)U32(4));
        strs = Table((int)U32(8));
        var sb = new StringBuilder();
        int root = (int)U32(12);
        if (root == 0) sb.Append("null"); else Node(sb, b[root], (uint)root);
        return sb.ToString();
    }

    static void Str(StringBuilder sb, string s) {
        sb.Append('"');
        foreach (char c in s) {
            if (c == '"' || c == '\\') sb.Append('\\').Append(c);
            else if (c < 0x20) sb.AppendFormat("\\u{0:x4}", (int)c);
            else sb.Append(c);
        }
        sb.Append('"');
    }

    static void Node(StringBuilder sb, int type, uint v) {
        int o = (int)v;
        switch (type) {
            case 0xA0: Str(sb, strs[o]); break;
            case 0xA1: case 0xA2: sb.Append("\"<binary>\""); break;
            case 0xD0: sb.Append(v != 0 ? "true" : "false"); break;
            case 0xD1: sb.Append((int)v); break;
            case 0xD2: sb.Append(BitConverter.ToSingle(BitConverter.GetBytes(v), 0).ToString("R", CultureInfo.InvariantCulture)); break;
            case 0xD3: sb.Append(v); break;
            case 0xD4: sb.Append(BitConverter.ToInt64(Raw(o, 8), 0)); break;
            case 0xD5: sb.Append(BitConverter.ToUInt64(Raw(o, 8), 0)); break;
            case 0xD6: sb.Append(BitConverter.ToDouble(Raw(o, 8), 0).ToString("R", CultureInfo.InvariantCulture)); break;
            case 0xFF: sb.Append("null"); break;
            case 0xC0: {
                int n = U24(o + 1), vals = o + ((4 + n + 3) & ~3);
                sb.Append('[');
                for (int i = 0; i < n; i++) { if (i > 0) sb.Append(','); Node(sb, b[o + 4 + i], U32(vals + i * 4)); }
                sb.Append(']');
                break;
            }
            case 0xC1: {
                int n = U24(o + 1);
                sb.Append('{');
                for (int i = 0; i < n; i++) {
                    int e = o + 4 + i * 8;
                    if (i > 0) sb.Append(',');
                    Str(sb, keys[U24(e)]); sb.Append(':');
                    Node(sb, b[e + 3], U32(e + 4));
                }
                sb.Append('}');
                break;
            }
            case 0x20: case 0x21: {
                // hash map: u32 (0x20) or u64 (0x21) hashes, then values, then a type byte per entry
                int n = U24(o + 1), hs = type == 0x20 ? 4 : 8, es = hs + 4;
                sb.Append('{');
                for (int i = 0; i < n; i++) {
                    int e = o + 4 + i * es;
                    if (i > 0) sb.Append(',');
                    Str(sb, type == 0x20 ? U32(e).ToString("x8") : BitConverter.ToUInt64(Raw(e, 8), 0).ToString("x16"));
                    sb.Append(':');
                    Node(sb, b[o + 4 + n * es + i], U32(e + hs));
                }
                sb.Append('}');
                break;
            }
            default: throw new Exception("unknown BYML node type 0x" + type.ToString("x2") + " at " + o);
        }
    }
}
