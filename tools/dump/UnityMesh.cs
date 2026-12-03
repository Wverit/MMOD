// A Unity Mesh asset as positions, normals, UVs and triangles (per sub-mesh), written as OBJ.
// Handles the vertex data layouts of Unity 5 to 6 and compressed meshes.

using System.Globalization;
using System.Text;
using AssetsTools.NET;

namespace MMOD.Dump;

internal sealed class UnityMesh
{
    public float[] Positions = Array.Empty<float>();  // x, y, z per vertex
    public float[] Normals = Array.Empty<float>();
    public float[] Uvs = Array.Empty<float>();        // u, v per vertex
    public List<int[]> SubMeshes = new();              // triangles: 3 vertex indices each

    public delegate byte[] StreamReader(string path, long offset, long size);

    public static UnityMesh? Read(AssetTypeValueField mesh, int unityYear, StreamReader streamed)
    {
        var result = new UnityMesh();
        var vertexData = mesh["m_VertexData"];
        var vertexCount = vertexData.IsDummy ? 0 : (int)vertexData["m_VertexCount"].AsUInt;
        if (vertexCount > 0)
        {
            ReadVertexData(result, vertexData, vertexCount, unityYear, mesh["m_StreamData"], streamed);
            ReadIndices(result, mesh, vertexCount);
        }
        else if (!mesh["m_CompressedMesh"].IsDummy)
        {
            ReadCompressed(result, mesh);
        }
        return result;
    }

    // ---- Uncompressed vertex data --------------------------------------------------------------

    private enum Format { Float, Float16, UNorm8, SNorm8, UNorm16, SNorm16, UInt8, SInt8, UInt16, SInt16, UInt32, SInt32 }

    private static int SizeOf(Format f) => f switch
    {
        Format.Float or Format.UInt32 or Format.SInt32 => 4,
        Format.Float16 or Format.UNorm16 or Format.SNorm16 or Format.UInt16 or Format.SInt16 => 2,
        _ => 1,
    };

    // Before Unity 2019 the formats were numbered differently.
    private static Format ToFormat(int raw, int year)
    {
        if (year >= 2019) return (Format)raw;
        return raw switch { 0 => Format.Float, 1 => Format.Float16, 2 => Format.UNorm8, 3 => Format.UInt8, 4 => Format.UInt32, _ => Format.Float };
    }

    private static float ReadComponent(byte[] d, int at, Format f) => f switch
    {
        Format.Float => BitConverter.ToSingle(d, at),
        Format.Float16 => (float)BitConverter.ToHalf(d, at),
        Format.UNorm8 => d[at] / 255f,
        Format.SNorm8 => Math.Max((sbyte)d[at] / 127f, -1f),
        Format.UNorm16 => BitConverter.ToUInt16(d, at) / 65535f,
        Format.SNorm16 => Math.Max(BitConverter.ToInt16(d, at) / 32767f, -1f),
        Format.UInt8 => d[at],
        Format.SInt8 => (sbyte)d[at],
        Format.UInt16 => BitConverter.ToUInt16(d, at),
        Format.SInt16 => BitConverter.ToInt16(d, at),
        Format.UInt32 => BitConverter.ToUInt32(d, at),
        Format.SInt32 => BitConverter.ToInt32(d, at),
        _ => 0,
    };

    private record Channel(int Stream, int Offset, Format Format, int Dimension);

    private static void ReadVertexData(UnityMesh result, AssetTypeValueField vertexData, int vertexCount, int year,
                                       AssetTypeValueField streamData, StreamReader streamed)
    {
        var channels = vertexData["m_Channels"]["Array"].Children
                           .Select(c => new Channel(c["stream"].AsInt, c["offset"].AsInt, ToFormat(c["format"].AsInt, year), c["dimension"].AsInt & 0xF))
                           .ToList();
        var data = Bytes(vertexData["m_DataSize"]);
        if (data.Length == 0 && !streamData.IsDummy && streamData["size"].AsLong > 0)
        {
            data = streamed(streamData["path"].AsString, streamData["offset"].AsLong, streamData["size"].AsLong);
        }
        if (data.Length == 0) return;

        // Where each stream starts and how far apart its vertices are.
        var streamCount = channels.Count == 0 ? 0 : channels.Max(c => c.Stream) + 1;
        var starts = new int[streamCount];
        var strides = new int[streamCount];
        var listed = vertexData["m_Streams"];
        if (!listed.IsDummy && listed["Array"].Children.Count > 0)
        {
            var s = listed["Array"].Children;
            for (var i = 0; i < Math.Min(streamCount, s.Count); ++i)
            {
                starts[i] = (int)s[i]["offset"].AsUInt;
                strides[i] = s[i]["stride"].AsInt;
            }
        }
        else
        {
            var offset = 0;
            for (var i = 0; i < streamCount; ++i)
            {
                strides[i] = channels.Where(c => c.Stream == i && c.Dimension > 0).Sum(c => SizeOf(c.Format) * c.Dimension);
                starts[i] = offset;
                offset += vertexCount * strides[i];
                offset = (offset + 15) & ~15;
            }
        }

        // Which channel is what: Unity 2018 added tangents and colours before the UVs.
        int position = 0, normal = 1, uv0 = year >= 2018 ? 4 : 3;
        float[] Take(int index, int want)
        {
            if (index >= channels.Count) return Array.Empty<float>();
            var c = channels[index];
            if (c.Dimension == 0) return Array.Empty<float>();
            var size = SizeOf(c.Format);
            var outp = new float[vertexCount * want];
            for (var v = 0; v < vertexCount; ++v)
            {
                var at = starts[c.Stream] + v * strides[c.Stream] + c.Offset;
                for (var k = 0; k < Math.Min(want, c.Dimension); ++k)
                {
                    var p = at + k * size;
                    if (p + size > data.Length) return Array.Empty<float>();
                    outp[v * want + k] = ReadComponent(data, p, c.Format);
                }
            }
            return outp;
        }
        result.Positions = Take(position, 3);
        result.Normals = Take(normal, 3);
        result.Uvs = Take(uv0, 2);
    }

    private static void ReadIndices(UnityMesh result, AssetTypeValueField mesh, int vertexCount)
    {
        var buffer = Bytes(mesh["m_IndexBuffer"]);
        var wide = !mesh["m_IndexFormat"].IsDummy && mesh["m_IndexFormat"].AsInt == 1;
        var size = wide ? 4 : 2;
        foreach (var sub in mesh["m_SubMeshes"]["Array"].Children)
        {
            var first = (int)sub["firstByte"].AsUInt / size;
            var count = (int)sub["indexCount"].AsUInt;
            var topology = sub["topology"].IsDummy ? 0 : sub["topology"].AsInt;
            var baseVertex = sub["baseVertex"].IsDummy ? 0 : (int)sub["baseVertex"].AsUInt;
            var indices = new int[count];
            for (var i = 0; i < count; ++i)
            {
                var at = (first + i) * size;
                if (at + size > buffer.Length) { count = i; break; }
                indices[i] = (wide ? (int)BitConverter.ToUInt32(buffer, at) : BitConverter.ToUInt16(buffer, at)) + baseVertex;
            }
            if (topology == 1) indices = Strip(indices.AsSpan(0, count));  // old triangle strips
            else if (topology != 0) continue;  // lines and points
            else indices = indices[..(count - count % 3)];
            if (indices.Any(i => i < 0 || i >= vertexCount)) continue;
            result.SubMeshes.Add(indices);
        }
    }

    private static int[] Strip(ReadOnlySpan<int> strip)
    {
        var tris = new List<int>();
        for (var i = 2; i < strip.Length; ++i)
        {
            int a = strip[i - 2], b = strip[i - 1], c = strip[i];
            if (a == b || b == c || a == c) continue;
            if ((i & 1) == 0) tris.AddRange(new[] { a, b, c });
            else tris.AddRange(new[] { b, a, c });
        }
        return tris.ToArray();
    }

    // ---- Compressed meshes ---------------------------------------------------------------------

    private static void ReadCompressed(UnityMesh result, AssetTypeValueField mesh)
    {
        var c = mesh["m_CompressedMesh"];
        result.Positions = Floats(c["m_Vertices"]);
        var vertexCount = result.Positions.Length / 3;
        var uv = Floats(c["m_UV"]);
        if (uv.Length >= vertexCount * 2) result.Uvs = uv[..(vertexCount * 2)];
        var triangles = Ints(c["m_Triangles"]);
        foreach (var sub in mesh["m_SubMeshes"]["Array"].Children)
        {
            var first = (int)sub["firstByte"].AsUInt / 2;
            var count = (int)sub["indexCount"].AsUInt;
            if (first + count > triangles.Length) continue;
            var indices = triangles.AsSpan(first, count - count % 3).ToArray();
            if (indices.Any(i => i < 0 || i >= vertexCount)) continue;
            result.SubMeshes.Add(indices);
        }
    }

    // Unity's PackedBitVector: numbers of `m_BitSize` bits each, in a row.
    private static uint[] Packed(AssetTypeValueField v)
    {
        var count = (int)v["m_NumItems"].AsUInt;
        var bits = v["m_BitSize"].IsDummy ? 0 : v["m_BitSize"].AsInt;
        var data = Bytes(v["m_Data"]);
        var result = new uint[count];
        if (bits == 0) return result;
        long bit = 0;
        for (var i = 0; i < count; ++i)
        {
            uint x = 0;
            for (var b = 0; b < bits; ++b, ++bit)
            {
                var index = (int)(bit >> 3);
                if (index >= data.Length) return result;
                if ((data[index] >> (int)(bit & 7) & 1) != 0) x |= 1u << b;
            }
            result[i] = x;
        }
        return result;
    }

    private static float[] Floats(AssetTypeValueField v)
    {
        if (v.IsDummy) return Array.Empty<float>();
        var raw = Packed(v);
        var bits = v["m_BitSize"].AsInt;
        var range = v["m_Range"].AsFloat;
        var start = v["m_Start"].AsFloat;
        var max = bits == 0 ? 1.0 : (double)((1UL << bits) - 1);
        return raw.Select(x => (float)(x / max * range + start)).ToArray();
    }

    private static int[] Ints(AssetTypeValueField v) => v.IsDummy ? Array.Empty<int>() : Packed(v).Select(x => (int)x).ToArray();

    private static byte[] Bytes(AssetTypeValueField field)
    {
        if (field.IsDummy) return Array.Empty<byte>();
        if (field.Value != null && field.Value.ValueType == AssetValueType.ByteArray) return field.AsByteArray;
        var array = field["Array"];
        if (array.IsDummy) return Array.Empty<byte>();
        if (array.Value != null && array.Value.ValueType == AssetValueType.ByteArray) return array.AsByteArray;
        return array.Children.Select(c => (byte)c.AsUInt).ToArray();
    }

    // ---- OBJ -----------------------------------------------------------------------------------

    // Unity is left-handed: x is turned round, and with it the triangles' winding.
    public void WriteObj(string path, string name)
    {
        var count = Positions.Length / 3;
        var ci = CultureInfo.InvariantCulture;
        using var w = new StreamWriter(path, false, new UTF8Encoding(false), 1 << 16);
        w.WriteLine("# Dumped by MMOD from a Unity mesh");
        w.WriteLine($"o {name}");
        for (var i = 0; i < count; ++i)
        {
            w.WriteLine(string.Format(ci, "v {0} {1} {2}", 0f - Positions[i * 3], Positions[i * 3 + 1], Positions[i * 3 + 2]));
        }
        var hasUv = Uvs.Length >= count * 2;
        var hasNormals = Normals.Length >= count * 3;
        if (hasUv) for (var i = 0; i < count; ++i) w.WriteLine(string.Format(ci, "vt {0} {1}", Uvs[i * 2], Uvs[i * 2 + 1]));
        if (hasNormals) for (var i = 0; i < count; ++i) w.WriteLine(string.Format(ci, "vn {0} {1} {2}", 0f - Normals[i * 3], Normals[i * 3 + 1], Normals[i * 3 + 2]));
        string Corner(int i)
        {
            var n = i + 1;
            return hasUv && hasNormals ? $"{n}/{n}/{n}" : hasUv ? $"{n}/{n}" : hasNormals ? $"{n}//{n}" : $"{n}";
        }
        for (var s = 0; s < SubMeshes.Count; ++s)
        {
            w.WriteLine($"g {name}_{s}");
            var t = SubMeshes[s];
            for (var i = 0; i + 2 < t.Length; i += 3) w.WriteLine($"f {Corner(t[i])} {Corner(t[i + 2])} {Corner(t[i + 1])}");
        }
    }
}
