// FMOD sound banks (FSB5), which Unity keeps its sounds in, as files people can play: Vorbis as
// .ogg (the stream FMOD stripped of its headers, rebuilt: FMOD's encoder used a known set of setup
// headers, looked up by checksum, from python-fsb5, MIT), PCM as .wav and MPEG as .mp3. The Vorbis
// rebuild follows python-fsb5's approach; the Ogg pages are written here.

using System.Buffers.Binary;
using System.IO.Compression;
using System.Text;

namespace MMOD.Dump;

internal sealed class FmodSound
{
    public string Extension = "";
    public byte[] Data = Array.Empty<byte>();
}

internal static class FmodAudio
{
    private enum Codec { None, Pcm8, Pcm16, Pcm24, Pcm32, PcmFloat, GcAdpcm, ImaAdpcm, Vag, HeVag, Xma, Mpeg, Celt, At9, Xwma, Vorbis, FAdpcm }

    private static readonly Dictionary<int, int> Rates = new()
    {
        [1] = 8000, [2] = 11000, [3] = 11025, [4] = 16000, [5] = 22050, [6] = 24000, [7] = 32000, [8] = 44100, [9] = 48000,
    };

    // The sounds in a bank (Unity's have one), or why not.
    public static List<FmodSound> Read(byte[] bank, out string? problem)
    {
        problem = null;
        var sounds = new List<FmodSound>();
        if (bank.Length < 64 || Encoding.ASCII.GetString(bank, 0, 4) != "FSB5")
        {
            problem = "not an FMOD sound bank";
            return sounds;
        }
        var version = U32(bank, 4);
        var count = (int)U32(bank, 8);
        var headersSize = (int)U32(bank, 12);
        var namesSize = (int)U32(bank, 16);
        var dataSize = (int)U32(bank, 20);
        var codec = (Codec)U32(bank, 24);
        var headerSize = version == 0 ? 64 : 60;
        var at = headerSize;
        var samples = new List<(int rate, int channels, long offset, uint vorbisCrc)>();
        for (var i = 0; i < count; ++i)
        {
            var raw = BinaryPrimitives.ReadUInt64LittleEndian(bank.AsSpan(at));
            at += 8;
            var more = (raw & 1) != 0;
            var rate = Rates.GetValueOrDefault((int)(raw >> 1 & 0xF));
            var channels = (int)(raw >> 5 & 1) + 1;
            var offset = (long)(raw >> 6 & 0xFFFFFFF) * 16;
            uint crc = 0;
            while (more)
            {
                var chunk = U32(bank, at);
                at += 4;
                more = (chunk & 1) != 0;
                var size = (int)(chunk >> 1 & 0xFFFFFF);
                var type = (int)(chunk >> 25 & 0x7F);
                if (type == 1) channels = bank[at];
                else if (type == 2) rate = (int)U32(bank, at);
                else if (type == 11) crc = U32(bank, at);
                at += size;
            }
            samples.Add((rate, channels, offset, crc));
        }
        var dataStart = headerSize + headersSize + namesSize;
        for (var i = 0; i < samples.Count; ++i)
        {
            var (rate, channels, offset, crc) = samples[i];
            var end = i + 1 < samples.Count ? samples[i + 1].offset : dataSize;
            var start = dataStart + offset;
            var length = (int)Math.Min(end - offset, bank.Length - start);
            if (length <= 0) continue;
            var data = bank.AsSpan((int)start, length);
            switch (codec)
            {
                case Codec.Pcm8:
                case Codec.Pcm16:
                case Codec.Pcm24:
                case Codec.Pcm32:
                case Codec.PcmFloat:
                    sounds.Add(new FmodSound { Extension = ".wav", Data = Wav(data, rate, channels, codec) });
                    break;
                case Codec.Mpeg:
                    sounds.Add(new FmodSound { Extension = ".mp3", Data = data.ToArray() });
                    break;
                case Codec.Vorbis:
                    var ogg = Vorbis(data, rate, channels, crc, out problem);
                    if (ogg != null) sounds.Add(new FmodSound { Extension = ".ogg", Data = ogg });
                    break;
                case Codec.ImaAdpcm:
                    sounds.Add(new FmodSound { Extension = ".wav", Data = Wav(ImaAdpcm(data, channels), rate, channels, Codec.Pcm16) });
                    break;
                default:
                    problem = $"FMOD's {codec} sound format";
                    break;
            }
        }
        return sounds;
    }

    // ---- IMA ADPCM (FMOD's: Xbox-style blocks) -------------------------------------------------

    private static readonly int[] ImaSteps =
    {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767,
    };

    private static readonly int[] ImaIndexChange = { -1, -1, -1, -1, 2, 4, 6, 8 };

    // Blocks of 36 bytes per channel: each channel's 4-byte header (a sample and a step index),
    // then 4 bytes (8 samples) of each channel in turn; 64 samples per channel per block.
    private static byte[] ImaAdpcm(ReadOnlySpan<byte> data, int channels)
    {
        var block = 36 * channels;
        var blocks = data.Length / block;
        var output = new short[blocks * 64 * channels];
        var history = new int[channels];
        var index = new int[channels];
        for (var b = 0; b < blocks; ++b)
        {
            var at = b * block;
            for (var c = 0; c < channels; ++c)
            {
                history[c] = BinaryPrimitives.ReadInt16LittleEndian(data[(at + c * 4)..]);
                index[c] = Math.Clamp((int)data[at + c * 4 + 2], 0, 88);
            }
            var body = at + 4 * channels;
            for (var group = 0; group < 8; ++group)
            {
                for (var c = 0; c < channels; ++c)
                {
                    var chunk = body + (group * channels + c) * 4;
                    for (var k = 0; k < 8; ++k)
                    {
                        var nibble = data[chunk + k / 2] >> (k % 2 * 4) & 0xF;
                        var step = ImaSteps[index[c]];
                        var diff = step >> 3;
                        if ((nibble & 1) != 0) diff += step >> 2;
                        if ((nibble & 2) != 0) diff += step >> 1;
                        if ((nibble & 4) != 0) diff += step;
                        history[c] = Math.Clamp(history[c] + ((nibble & 8) != 0 ? -diff : diff), -32768, 32767);
                        index[c] = Math.Clamp(index[c] + ImaIndexChange[nibble & 7], 0, 88);
                        output[(b * 64 + group * 8 + k) * channels + c] = (short)history[c];
                    }
                }
            }
        }
        var bytes = new byte[output.Length * 2];
        Buffer.BlockCopy(output, 0, bytes, 0, bytes.Length);
        return bytes;
    }

    private static uint U32(byte[] b, int at) => BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at));

    // ---- WAV -----------------------------------------------------------------------------------

    private static byte[] Wav(ReadOnlySpan<byte> data, int rate, int channels, Codec codec)
    {
        var bits = codec switch { Codec.Pcm8 => 8, Codec.Pcm16 => 16, Codec.Pcm24 => 24, _ => 32 };
        var format = codec == Codec.PcmFloat ? 3 : 1;
        using var m = new MemoryStream();
        using var w = new BinaryWriter(m);
        w.Write(Encoding.ASCII.GetBytes("RIFF"));
        w.Write(36 + data.Length);
        w.Write(Encoding.ASCII.GetBytes("WAVEfmt "));
        w.Write(16);
        w.Write((short)format);
        w.Write((short)channels);
        w.Write(rate);
        w.Write(rate * channels * bits / 8);
        w.Write((short)(channels * bits / 8));
        w.Write((short)bits);
        w.Write(Encoding.ASCII.GetBytes("data"));
        w.Write(data.Length);
        w.Write(data);
        w.Flush();
        return m.ToArray();
    }

    // ---- Vorbis --------------------------------------------------------------------------------

    private static Dictionary<uint, byte[]>? setups_;
    private static readonly object SetupLock = new();

    private static Dictionary<uint, byte[]> Setups()
    {
        lock (SetupLock)
        {
            if (setups_ != null) return setups_;
            var table = new Dictionary<uint, byte[]>();
            var file = Path.Combine(AppContext.BaseDirectory, "fsb-vorbis-setup.bin");
            if (File.Exists(file))
            {
                using var gz = new GZipStream(File.OpenRead(file), CompressionMode.Decompress);
                using var r = new BinaryReader(gz);
                var count = r.ReadUInt32();
                for (var i = 0; i < count; ++i)
                {
                    var crc = r.ReadUInt32();
                    var length = r.ReadInt32();
                    table[crc] = r.ReadBytes(length);
                }
            }
            return setups_ = table;
        }
    }

    private static byte[]? Vorbis(ReadOnlySpan<byte> data, int rate, int channels, uint crc, out string? problem)
    {
        problem = null;
        if (!Setups().TryGetValue(crc, out var setup))
        {
            problem = "an FMOD Vorbis setup MMOD doesn't know";
            return null;
        }
        var modes = ModeBlockFlags(setup);
        if (modes == null)
        {
            problem = "an FMOD Vorbis setup MMOD couldn't read";
            return null;
        }
        var modeBits = Ilog(modes.Length - 1);
        const int shortBlock = 0x100, longBlock = 0x800;

        var ogg = new OggWriter(1);
        ogg.Packet(Identification(rate, channels, shortBlock, longBlock), 0, flush: true, first: true);
        ogg.Packet(Comment(), 0);
        ogg.Packet(setup, 0, flush: true);

        long granule = 0;
        var previous = 0;
        var at = 0;
        while (at + 2 <= data.Length)
        {
            var size = BinaryPrimitives.ReadUInt16LittleEndian(data[at..]);
            at += 2;
            if (size == 0 || at + size > data.Length) break;
            var packet = data.Slice(at, size).ToArray();
            at += size;
            var last = at + 2 > data.Length || BinaryPrimitives.ReadUInt16LittleEndian(data[at..]) == 0;
            // The packet's block size: its mode number (after the packet-type bit) says long or short.
            var mode = modeBits == 0 ? 0 : (int)(ReadBits(packet, 1, modeBits));
            var block = mode < modes.Length && modes[mode] ? longBlock : shortBlock;
            granule = previous == 0 ? 0 : granule + (block + previous) / 4;
            previous = block;
            ogg.Packet(packet, granule, last: last);
        }
        ogg.Finish();
        return ogg.ToArray();
    }

    private static int Ilog(int v)
    {
        var n = 0;
        while (v > 0) { ++n; v >>= 1; }
        return n;
    }

    private static long ReadBits(byte[] packet, int start, int count)
    {
        long value = 0;
        for (var i = 0; i < count; ++i)
        {
            var bit = start + i;
            if (bit >> 3 >= packet.Length) break;
            if ((packet[bit >> 3] >> (bit & 7) & 1) != 0) value |= 1L << i;
        }
        return value;
    }

    // The setup header ends with its modes (1 bit block flag, 16 + 16 zero bits, 8 bit mapping
    // each) after a 6 bit count, then a framing bit. Read from the end, without the codebooks.
    private static bool[]? ModeBlockFlags(byte[] setup)
    {
        var lastByte = setup.Length - 1;
        while (lastByte >= 0 && setup[lastByte] == 0) --lastByte;
        if (lastByte < 0) return null;
        var framing = lastByte * 8 + 7;
        while ((setup[framing >> 3] >> (framing & 7) & 1) == 0) --framing;
        // How many 41-bit modes could be in a row before the framing bit.
        var possible = 0;
        while (possible < 64)
        {
            var start = framing - 41 * (possible + 1);
            if (start < 0) break;
            if (ReadBits(setup, start + 1, 16) != 0 || ReadBits(setup, start + 17, 16) != 0) break;
            ++possible;
        }
        for (var n = possible; n >= 1; --n)
        {
            var countAt = framing - 41 * n - 6;
            if (countAt < 0 || ReadBits(setup, countAt, 6) != n - 1) continue;
            var flags = new bool[n];
            for (var i = 0; i < n; ++i) flags[i] = ReadBits(setup, framing - 41 * (n - i), 1) == 1;
            return flags;
        }
        return null;
    }

    private static byte[] Identification(int rate, int channels, int shortBlock, int longBlock)
    {
        var p = new byte[30];
        p[0] = 1;
        Encoding.ASCII.GetBytes("vorbis").CopyTo(p, 1);
        // version 0 (bytes 7..10)
        p[11] = (byte)channels;
        BinaryPrimitives.WriteInt32LittleEndian(p.AsSpan(12), rate);
        // bitrates: 0 (16..27)
        p[28] = (byte)(Ilog(shortBlock) - 1 | Ilog(longBlock) - 1 << 4);
        p[29] = 1;  // framing
        return p;
    }

    private static byte[] Comment()
    {
        var vendor = Encoding.ASCII.GetBytes("MMOD");
        var p = new byte[7 + 4 + vendor.Length + 4 + 1];
        p[0] = 3;
        Encoding.ASCII.GetBytes("vorbis").CopyTo(p, 1);
        BinaryPrimitives.WriteInt32LittleEndian(p.AsSpan(7), vendor.Length);
        vendor.CopyTo(p, 11);
        // no comments (4 zero bytes), then the framing bit
        p[^1] = 1;
        return p;
    }
}

// Ogg pages (https://xiph.org/ogg/doc/framing.html).
internal sealed class OggWriter
{
    private readonly MemoryStream out_ = new();
    private readonly int serial_;
    private int sequence_;
    private readonly List<byte> lacing_ = new();
    private readonly MemoryStream body_ = new();
    private long granule_ = -1;  // of the last packet finished on the page being made
    private bool first_;
    private bool continued_;

    public OggWriter(int serial) => serial_ = serial;

    public void Packet(byte[] packet, long granule, bool flush = false, bool first = false, bool last = false)
    {
        if (first) first_ = true;
        var left = packet.Length;
        var at = 0;
        while (true)
        {
            var piece = Math.Min(left, 255);
            lacing_.Add((byte)piece);
            body_.Write(packet, at, piece);
            at += piece;
            left -= piece;
            if (lacing_.Count == 255)
            {
                var done = piece < 255;
                if (done) granule_ = granule;
                Page(false, !done);
                if (done) break;
                continue;
            }
            if (piece < 255) break;
        }
        granule_ = granule;
        if (last) Page(true, false);
        else if (flush || body_.Length >= 4096) Page(false, false);
    }

    public void Finish()
    {
        if (lacing_.Count > 0) Page(true, false);
    }

    // `partial`: the page ends in the middle of a packet.
    private void Page(bool last, bool partial)
    {
        var header = new byte[27 + lacing_.Count];
        Encoding.ASCII.GetBytes("OggS").CopyTo(header, 0);
        header[5] = (byte)((continued_ ? 1 : 0) | (first_ ? 2 : 0) | (last ? 4 : 0));
        BinaryPrimitives.WriteInt64LittleEndian(header.AsSpan(6), partial ? -1 : granule_);
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(14), serial_);
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(18), sequence_++);
        header[26] = (byte)lacing_.Count;
        lacing_.CopyTo(header, 27);
        var body = body_.ToArray();
        var crc = Crc(Crc(0, header), body);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(22), crc);
        out_.Write(header);
        out_.Write(body);
        lacing_.Clear();
        body_.SetLength(0);
        first_ = false;
        continued_ = partial;
    }

    public byte[] ToArray() => out_.ToArray();

    private static readonly uint[] Table = MakeTable();

    private static uint[] MakeTable()
    {
        var t = new uint[256];
        for (uint i = 0; i < 256; ++i)
        {
            var r = i << 24;
            for (var k = 0; k < 8; ++k) r = (r & 0x80000000u) != 0 ? r << 1 ^ 0x04C11DB7u : r << 1;
            t[i] = r;
        }
        return t;
    }

    private static uint Crc(uint crc, byte[] data)
    {
        foreach (var b in data) crc = crc << 8 ^ Table[(crc >> 24 ^ b) & 0xFF];
        return crc;
    }
}
