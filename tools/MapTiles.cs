using System;
using System.IO;
using System.Text;

// Reads one map tile texture (a BNTX file holding one ASTC texture) and writes it as a .astc file (linear block
// order) that astcenc can decompress. Switch textures are stored "block linear": blocks are grouped into 64-byte x
// 8-row GOBs stacked (1 << blockHeightLog2) GOBs high; Deswizzle undoes that.
public static class MapTiles {
    public static string ToAstc(byte[] bntx, string astcPath) {
        int brti = IndexOf(bntx, Encoding.ASCII.GetBytes("BRTI"));
        if (brti < 0) throw new Exception("no BRTI");
        uint format = BitConverter.ToUInt32(bntx, brti + 0x1c);
        int width = BitConverter.ToInt32(bntx, brti + 0x24), height = BitConverter.ToInt32(bntx, brti + 0x28);
        int blockHeightLog2 = BitConverter.ToInt32(bntx, brti + 0x34) & 7;
        int imageSize = BitConverter.ToInt32(bntx, brti + 0x50);
        long ptrs = BitConverter.ToInt64(bntx, brti + 0x70);
        long data = BitConverter.ToInt64(bntx, (int)ptrs);
        int bx, by;
        switch (format >> 8) {
            case 0x2d: bx = 4; by = 4; break;
            case 0x34: bx = 8; by = 8; break;
            case 0x3a: bx = 12; by = 12; break;
            default: throw new Exception(string.Format("format 0x{0:x} not handled", format));
        }
        int bw = (width + bx - 1) / bx, bh = (height + by - 1) / by;
        byte[] linear = Deswizzle(bntx, (int)data, imageSize, bw, bh, 16, blockHeightLog2);
        using (var w = new BinaryWriter(File.Create(astcPath))) {
            w.Write(new byte[] { 0x13, 0xab, 0xa1, 0x5c, (byte)bx, (byte)by, 1 });
            w.Write(new byte[] { (byte)width, (byte)(width >> 8), (byte)(width >> 16) });
            w.Write(new byte[] { (byte)height, (byte)(height >> 8), (byte)(height >> 16) });
            w.Write(new byte[] { 1, 0, 0 });
            w.Write(linear);
        }
        return string.Format("{0}x{1} astc {2}x{3} format 0x{4:x} bh {5}", width, height, bx, by, format, blockHeightLog2);
    }

    // Element (block) coordinates -> byte offset in the block-linear image (Tegra X1 GOB layout).
    static byte[] Deswizzle(byte[] src, int baseOff, int size, int widthElems, int heightElems, int bpp, int blockHeightLog2) {
        int blockHeight = 1 << blockHeightLog2;
        int widthBytes = widthElems * bpp;
        int gobsPerRow = (widthBytes + 63) / 64;
        var dst = new byte[widthElems * heightElems * bpp];
        for (int y = 0; y < heightElems; y++) {
            for (int x = 0; x < widthBytes; x += bpp) {
                int gob = (y / (8 * blockHeight)) * blockHeight * 512 * gobsPerRow + (x / 64) * 512 * blockHeight + ((y % (8 * blockHeight)) / 8) * 512;
                int x2 = x % 64, y2 = y % 8;
                int addr = gob + (x2 / 32) * 256 + (y2 / 2) * 64 + ((x2 % 32) / 16) * 32 + (y2 % 2) * 16 + (x2 % 16);
                if (addr + bpp > size) continue;
                Buffer.BlockCopy(src, baseOff + addr, dst, y * widthBytes + x, bpp);
            }
        }
        return dst;
    }

    static int IndexOf(byte[] hay, byte[] needle) {
        for (int i = 0; i + needle.Length <= hay.Length; i++) {
            int j = 0;
            while (j < needle.Length && hay[i + j] == needle[j]) j++;
            if (j == needle.Length) return i;
        }
        return -1;
    }
}
