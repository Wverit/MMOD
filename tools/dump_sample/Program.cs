// Makes a small fake Unity game's data files for the tests of Tools > Dump game files:
//   <out>/Fake_Data/sharedassets0.assets   (Unity 2021.3, without type trees, as games ship them)
//   <out>/Fake_Data/sharedassets0.resource (an FMOD sound bank)
// with a 4x4 texture ("Checker"), a text asset ("items"), a one-triangle mesh ("Tri") and a
// sound ("Beep", 16-bit PCM). Built with AssetsTools.NET (MIT) and its class database.
//
//   MMOD-DumpSample <classdata.tpk> <out folder> [<Godot pack to write>]
//
// and, given a third path, a fake Godot game's pack there (GodotSample.cs).

using System.Text;
using AssetsTools.NET;
using AssetsTools.NET.Extra;

const string Version = "2021.3.0f1";
var tpk = args[0];
var data = Path.Combine(args[1], "Fake_Data");
Directory.CreateDirectory(data);

var manager = new AssetsManager();
manager.LoadClassPackage(tpk);
var classes = manager.LoadClassDatabaseFromPackage(Version);

var file = new AssetsFile
{
    Header = new AssetsFileHeader { Version = 22, Endianness = false },
    Metadata = new AssetsFileMetadata
    {
        UnityVersion = Version,
        TargetPlatform = 19,  // Windows
        TypeTreeEnabled = false,
        TypeTreeTypes = new List<TypeTreeType>(),
        AssetInfos = new List<AssetFileInfo>(),
        ScriptTypes = new List<AssetPPtr>(),
        Externals = new List<AssetsFileExternal>(),
        RefTypes = new List<TypeTreeType>(),
        UserInformation = "",
    },
};

long nextId = 1;
AssetTypeValueField New(AssetClassID type)
{
    var template = new AssetTypeTemplateField();
    template.FromClassDatabase(classes, classes.FindAssetClassByID((int)type), false);
    return ValueBuilder.DefaultValueFieldFromTemplate(template);
}

// Each class once in the file's type list (with no type tree, as in shipped games).
int TypeIndex(AssetClassID type)
{
    var types = file.Metadata.TypeTreeTypes;
    var index = types.FindIndex(t => t.TypeId == (int)type);
    if (index >= 0) return index;
    types.Add(new TypeTreeType
    {
        TypeId = (int)type,
        IsStrippedType = false,
        ScriptTypeIndex = 0xFFFF,
        ScriptIdHash = new Hash128(new byte[16]),
        TypeHash = new Hash128(new byte[16]),
        TypeDependencies = Array.Empty<int>(),
    });
    return types.Count - 1;
}

void Add(AssetClassID type, AssetTypeValueField value)
{
    var info = new AssetFileInfo
    {
        PathId = nextId++,
        TypeIdOrIndex = TypeIndex(type),
        TypeId = (int)type,
        ScriptTypeIndex = 0xFFFF,
    };
    info.SetNewData(value);
    file.Metadata.AddAssetInfo(info);
}

void AddArrayItem(AssetTypeValueField array, Action<AssetTypeValueField> fill)
{
    var item = ValueBuilder.DefaultValueFieldFromArrayTemplate(array["Array"]);
    fill(item);
    array["Array"].Children.Add(item);
}

void SetBytes(AssetTypeValueField field, byte[] bytes)
{
    var target = field.Value != null && field.Value.ValueType == AssetValueType.ByteArray ? field : field["Array"];
    target.AsByteArray = bytes;
}

// A 4x4 RGBA texture. Unity keeps the bottom row first: the bottom row is blue, the rest red.
var texture = New(AssetClassID.Texture2D);
texture["m_Name"].AsString = "Checker";
texture["m_Width"].AsInt = 4;
texture["m_Height"].AsInt = 4;
texture["m_CompleteImageSize"].AsUInt = 64;
texture["m_TextureFormat"].AsInt = 4;  // RGBA32
texture["m_MipCount"].AsInt = 1;
texture["m_ImageCount"].AsInt = 1;
texture["m_TextureDimension"].AsInt = 2;
var pixels = new byte[64];
for (var i = 0; i < 16; ++i)
{
    var bottom = i < 4;
    pixels[i * 4] = (byte)(bottom ? 0 : 255);
    pixels[i * 4 + 2] = (byte)(bottom ? 255 : 0);
    pixels[i * 4 + 3] = 255;
}
SetBytes(texture["image data"], pixels);
Add(AssetClassID.Texture2D, texture);

var text = New(AssetClassID.TextAsset);
text["m_Name"].AsString = "items";
text["m_Script"].AsString = "{\"sword\": 12, \"shield\": 7}";
Add(AssetClassID.TextAsset, text);

// One triangle: positions only (channel 0, three floats), 16-bit indices.
var mesh = New(AssetClassID.Mesh);
mesh["m_Name"].AsString = "Tri";
AddArrayItem(mesh["m_SubMeshes"], s =>
{
    s["firstByte"].AsUInt = 0;
    s["indexCount"].AsUInt = 3;
    s["topology"].AsInt = 0;
    s["vertexCount"].AsUInt = 3;
});
SetBytes(mesh["m_IndexBuffer"], new byte[] { 0, 0, 1, 0, 2, 0 });
mesh["m_IndexFormat"].AsInt = 0;
var vertexData = mesh["m_VertexData"];
vertexData["m_VertexCount"].AsUInt = 3;
for (var c = 0; c < 14; ++c)
{
    AddArrayItem(vertexData["m_Channels"], ch =>
    {
        ch["stream"].AsByte = 0;
        ch["offset"].AsByte = 0;
        ch["format"].AsByte = 0;
        ch["dimension"].AsByte = (byte)(c == 0 ? 3 : 0);
    });
}
var positions = new float[] { 0, 0, 0, 1, 0, 0, 0, 2, 0 };
var vertexBytes = new byte[positions.Length * 4];
Buffer.BlockCopy(positions, 0, vertexBytes, 0, vertexBytes.Length);
SetBytes(vertexData["m_DataSize"], vertexBytes);
Add(AssetClassID.Mesh, mesh);

// A sound: an FMOD bank with 100 samples of 16-bit PCM, 16000 Hz, mono.
var pcm = new byte[200];
for (var i = 0; i < 100; ++i) BitConverter.GetBytes((short)(i * 300)).CopyTo(pcm, i * 2);
using (var bank = new MemoryStream())
using (var w = new BinaryWriter(bank))
{
    w.Write(Encoding.ASCII.GetBytes("FSB5"));
    w.Write(1);            // version
    w.Write(1);            // samples
    w.Write(8);            // sample headers
    w.Write(0);            // names
    w.Write(pcm.Length);   // data
    w.Write(2);            // PCM16
    w.Write(new byte[32]);
    w.Write((ulong)4 << 1 | 0UL << 5 | 0UL << 6 | 100UL << 34);  // 16000 Hz, mono, offset 0
    w.Write(pcm);
    w.Flush();
    File.WriteAllBytes(Path.Combine(data, "sharedassets0.resource"), bank.ToArray());

    var clip = New(AssetClassID.AudioClip);
    clip["m_Name"].AsString = "Beep";
    clip["m_Channels"].AsInt = 1;
    clip["m_Frequency"].AsInt = 16000;
    clip["m_BitsPerSample"].AsInt = 16;
    clip["m_Resource"]["m_Source"].AsString = "sharedassets0.resource";
    clip["m_Resource"]["m_Offset"].AsULong = 0;
    clip["m_Resource"]["m_Size"].AsULong = (ulong)bank.Length;
    clip["m_CompressionFormat"].AsInt = 0;
    Add(AssetClassID.AudioClip, clip);
}

using (var writer = new AssetsFileWriter(Path.Combine(data, "sharedassets0.assets")))
{
    file.Write(writer, 0);
}
Console.WriteLine($"Wrote {Path.Combine(data, "sharedassets0.assets")}");
if (args.Length > 2) GodotSample.Write(args[2]);
// and, given a fourth, a fake Unreal game's containers in that folder (UnrealSample.cs).
if (args.Length > 3) UnrealSample.Write(args[3]);
