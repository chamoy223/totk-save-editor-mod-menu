using System.Buffers.Binary;
using System.Text;

namespace SaveEditorApp;

// MurmurHash3 x86_32, seed 0: TotK save keys are hashes of their names.
static class Murmur
{
    public static uint Hash(string s)
    {
        var d = Encoding.UTF8.GetBytes(s);
        uint h = 0, k;
        const uint c1 = 0xcc9e2d51, c2 = 0x1b873593;
        int n = d.Length, nb = n & ~3;
        for (int i = 0; i < nb; i += 4)
        {
            k = BitConverter.ToUInt32(d, i);
            k *= c1; k = k << 15 | k >> 17; k *= c2; h ^= k; h = h << 13 | h >> 19; h = h * 5 + 0xe6546b64;
        }
        k = 0;
        int t = n & 3;
        if (t >= 3) k ^= (uint)d[nb + 2] << 16;
        if (t >= 2) k ^= (uint)d[nb + 1] << 8;
        if (t >= 1) { k ^= d[nb]; k *= c1; k = k << 15 | k >> 17; k *= c2; h ^= k; }
        h ^= (uint)n; h ^= h >> 16; h *= 0x85ebca6b; h ^= h >> 13; h *= 0xc2b2ae35; h ^= h >> 16;
        return h;
    }
}

// A save key: its name (hashed) or, for keys whose name isn't known, the hash itself.
readonly record struct Key(uint Hash)
{
    public static implicit operator Key(string name) => new(Murmur.Hash(name));
    public static implicit operator Key(uint hash) => new(hash);
}

// progress.sav. Header: magic 0x01020304, version, offset of the data area. Then 8-byte entries (hash, value) from 0x20;
// an entry with hash 0 starts a new type section (its value is the type index). Scalars are stored in the entry,
// arrays at the offset it holds: u32 count, then the elements (Str64 = 64 bytes, zero padded).
sealed class SaveFile
{
    public const int Bool = 0, Int = 2, IntArr = 3, Float = 4, EnumArr = 7, S64Arr = 17;
    public readonly byte[] Bytes;
    readonly Dictionary<uint, (int Type, uint Value, int Offset)> ent = new();

    public SaveFile(byte[] bytes)
    {
        Bytes = bytes;
        if (bytes.Length < 0x20 || U32(0) != 0x01020304) throw new InvalidDataException("Not a TotK progress.sav (bad magic).");
        int end = (int)U32(8), type = -1;
        for (int o = 0x20; o < end; o += 8)
        {
            uint h = U32(o), v = U32(o + 4);
            if (h == 0) { type = (int)v; continue; }
            ent[h] = (type, v, o);
        }
    }

    uint U32(int o) => BitConverter.ToUInt32(Bytes, o);
    (int Type, uint Value, int Offset) E(Key k) =>
        ent.TryGetValue(k.Hash, out var e) ? e : throw new KeyNotFoundException($"Missing save key 0x{k.Hash:x8}");
    Span<byte> At(int o, int n = 4) => Bytes.AsSpan(o, n);

    public bool Has(Key k) => ent.ContainsKey(k.Hash);
    public int Type(Key k) => E(k).Type;
    public int GetInt(Key k) => BinaryPrimitives.ReadInt32LittleEndian(At(E(k).Offset + 4));
    public void SetInt(Key k, int v) => BinaryPrimitives.WriteInt32LittleEndian(At(E(k).Offset + 4), v);
    public float GetFloat(Key k) => BinaryPrimitives.ReadSingleLittleEndian(At(E(k).Offset + 4));
    public void SetFloat(Key k, float v) => BinaryPrimitives.WriteSingleLittleEndian(At(E(k).Offset + 4), v);
    public int Len(Key k) => (int)U32((int)E(k).Value);

    int Elem(Key k, int i, int size) => (int)E(k).Value + 4 + size * i;
    public int GetI(Key k, int i) => BinaryPrimitives.ReadInt32LittleEndian(At(Elem(k, i, 4)));
    public void SetI(Key k, int i, int v) => BinaryPrimitives.WriteInt32LittleEndian(At(Elem(k, i, 4)), v);
    public uint GetU(Key k, int i) => BinaryPrimitives.ReadUInt32LittleEndian(At(Elem(k, i, 4)));
    public void SetU(Key k, int i, uint v) => BinaryPrimitives.WriteUInt32LittleEndian(At(Elem(k, i, 4)), v);

    public string GetS(Key k, int i)
    {
        var p = At(Elem(k, i, 64), 64);
        int n = p.IndexOf((byte)0);
        return Encoding.ASCII.GetString(n < 0 ? p : p[..n]);
    }

    public void SetS(Key k, int i, string s)
    {
        if (s.Length > 63) throw new ArgumentException("name too long");
        var p = At(Elem(k, i, 64), 64);
        p.Clear();
        Encoding.ASCII.GetBytes(s, p);
    }

    // Element of an Int, Enum or Str64 array, by the array's type.
    public object GetAny(Key k, int i) => Type(k) switch { S64Arr => GetS(k, i), EnumArr => GetU(k, i), _ => GetI(k, i) };

    public void SetAny(Key k, int i, object v)
    {
        switch (Type(k))
        {
            case S64Arr: SetS(k, i, (string)v); break;
            case EnumArr: SetU(k, i, Convert.ToUInt32(v)); break;
            default: SetI(k, i, Convert.ToInt32(v)); break;
        }
    }
}
