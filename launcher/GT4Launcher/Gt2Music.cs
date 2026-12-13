using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace GT4Launcher;

/// <summary>
/// The optional GT2 music pack: Gran Turismo 2's nine menu songs, made from the player's own GT2 disc image into the
/// music folder beside gt4pc.exe (src/hal/music_pack.cpp), where they share GT4's menu pages with its own songs.
/// Nothing from GT2 is shipped, and the image is only read.
///
/// The chain, all on the GT Mode (Simulation) disc:
/// - the image: raw 2352-byte CD sectors (.bin, with or without its .cue) or plain 2048-byte ones (.iso).
/// - ISO 9660 root: GT2.VOL, a "GTFS" volume. u16 at 8: offset count; u32 offsets at 0x10, each a sector-aligned start
///   with the previous file's padding in its low 11 bits. File 0 is that table, file 1 the names: 32 bytes each, u16
///   file index at 4, flags at 6 (1 a folder), name at 7.
/// - spu_02..10.seq ("SEQG"): the songs as 16 tracks of notes with lengths; gtmseq.ins ("INST"): their samples, regions
///   and programs. Both consoles play the same ADPCM with the same envelope registers, so the samples go over
///   untouched and the songs become GT4's own .sqt events.
/// GT2 squares (channel volume * velocity * program * region) and pans by sine; GT4 multiplies them once and has its
/// own pan table. Squaring velocity and volume here and pairing the pans gives the same mix.
/// </summary>
public static class Gt2Music
{
    /// <summary>One menu page: its songs, their level beside the page's own, and the programs whose notes take two
    /// voices each because one can't be loud enough.</summary>
    sealed record Page(string Name, string[] Songs, double Gain, int[] Doubled);

    // Levels measured against GT4's own songs on each page (in the game, or LUFS of both through the same synth).
    static readonly Page[] Pages =
    [
        new("map", ["spu_09", "spu_03", "spu_04", "spu_05", "spu_06"], 0.98048 * 1.4621771744567183, []), // World Map, East, North, South, West City
        new("home", ["spu_08"], 2.0748, [2, 10, 13, 28]),            // My Home
        new("license", ["spu_10"], 1.348962882591654, [0, 10, 15, 17]), // License
        new("hall", ["spu_07"], 1.333521432163324, []),              // race events: GT4's event lists
        new("gtauto", ["spu_02"], 1.840772001468956, [2, 27]),       // car wash
    ];

    public const int SongCount = 9;
    static string ManifestFile => Path.Combine(Paths.Music, "gt2-music.json");
    sealed record Manifest(string Disc, Dictionary<string, string> Files);

    public static object State()
    {
        var m = Load();
        int there = m?.Files.Keys.Count(f => File.Exists(Path.Combine(Paths.Music, f))) ?? 0;
        return new { installed = m is not null && there == m.Files.Count, incomplete = m is not null && there < m.Files.Count, disc = m?.Disc ?? "", songs = SongCount, running = Game.Running };
    }

    /// <summary>Makes the songs from a GT2 disc image and puts them in the music folder. Everything is made before
    /// anything is written, so a wrong or damaged image changes nothing.</summary>
    public static void Install(string image)
    {
        var files = Make(image, out var disc);
        var old = Load();
        Directory.CreateDirectory(Paths.Music);
        foreach (var (name, data) in files)
        {
            var path = Path.Combine(Paths.Music, name);
            // a song file put there by hand: kept beside it, and back when the pack is removed
            if (File.Exists(path) && old?.Files.GetValueOrDefault(name) is var was && Hash(File.ReadAllBytes(path)) is var now && now != was && now != Hash(data))
                File.Move(path, path + ".bak", true);
            File.WriteAllBytes(path + ".new", data);
        }
        foreach (var name in files.Keys)
            File.Move(Path.Combine(Paths.Music, name) + ".new", Path.Combine(Paths.Music, name), true);
        File.WriteAllText(ManifestFile, JsonSerializer.Serialize(new Manifest(disc, files.ToDictionary(f => f.Key, f => Hash(f.Value)))));
    }

    /// <summary>Takes the pack's own files out again; any the player changed or added stay.</summary>
    public static void Remove()
    {
        var m = Load();
        if (m is null) return;
        foreach (var (name, hash) in m.Files)
        {
            var path = Path.Combine(Paths.Music, name);
            if (File.Exists(path) && Hash(File.ReadAllBytes(path)) == hash) File.Delete(path);
            if (!File.Exists(path) && File.Exists(path + ".bak")) File.Move(path + ".bak", path);
        }
        File.Delete(ManifestFile);
        if (!Directory.EnumerateFileSystemEntries(Paths.Music).Any()) Directory.Delete(Paths.Music);
    }

    static Manifest? Load()
    {
        try
        {
            var m = File.Exists(ManifestFile) ? JsonSerializer.Deserialize<Manifest>(File.ReadAllText(ManifestFile)) : null;
            // names only: never a path out of the folder
            return m?.Files is { Count: > 0 } f && f.Keys.All(k => k == Path.GetFileName(k)) ? m : null;
        }
        catch (Exception x) when (x is IOException or JsonException or UnauthorizedAccessException) { return null; }
    }

    static string Hash(byte[] d) => Convert.ToHexString(SHA256.HashData(d));

    static Dictionary<string, byte[]> Make(string image, out string disc)
    {
        var file = ImageFile(image);
        disc = Path.GetFileName(file);
        try
        {
            using var f = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            var cd = new Cd(f, disc);
            var vol = new Volume(cd, cd.Find("GT2.VOL") ?? throw new ArgumentException(cd.Find("GT4.VOL") is not null
                ? "That's a Gran Turismo 4 disc. The songs come from Gran Turismo 2's GT Mode (Simulation) disc."
                : $"{disc} isn't a Gran Turismo 2 disc image: there is no GT2.VOL on it."));
            var songs = Pages.SelectMany(p => p.Songs).ToDictionary(s => s, s => vol.File(s + ".seq"));
            var ins = vol.File("gtmseq.ins");
            if (ins is null || songs.Values.Any(s => s is null))
                throw new ArgumentException("This Gran Turismo 2 disc doesn't have the menu songs. GT2 comes on two discs: choose the GT Mode (Simulation) disc, not the Arcade one.");
            var bank = new Bank(ins);
            var made = new Dictionary<string, byte[]>();
            foreach (var p in Pages)
            {
                var parsed = p.Songs.Select(s => new Song(songs[s]!)).ToList();
                made[p.Name + ".sqt"] = Pack(parsed.Select(s => s.Encode(bank, p.Gain, p.Doubled)).ToList());
                // a page of one song carries only its own programs; the map's five share the whole bank
                made[p.Name + ".ins"] = bank.Encode(p.Songs.Length > 1 ? null : parsed[0].Programs, p.Doubled);
            }
            return made;
        }
        catch (Exception x) when (x is EndOfStreamException or InvalidDataException or IndexOutOfRangeException or ArgumentOutOfRangeException or InvalidOperationException or KeyNotFoundException)
        {
            throw new ArgumentException($"{disc} can't be read as a Gran Turismo 2 disc: the image may be damaged or cut short.", x);
        }
    }

    /// <summary>The data file of what was picked: a .cue names its .bin.</summary>
    static string ImageFile(string path)
    {
        var ext = Path.GetExtension(path).ToLowerInvariant();
        if (ext is ".zip" or ".7z" or ".rar") throw new ArgumentException("Unpack that archive first, then choose the .cue, .bin or .iso inside it.");
        if (ext is ".chd" or ".pbp" or ".ecm") throw new ArgumentException($"{ext} images can't be read here. Convert it to .bin/.cue or .iso first.");
        if (ext != ".cue") return path;
        if (new FileInfo(path).Length > 1 << 20) throw new ArgumentException($"{Path.GetFileName(path)} isn't a cue sheet.");
        foreach (var line in File.ReadLines(path))
        {
            var t = line.Trim();
            if (!t.StartsWith("FILE ", StringComparison.OrdinalIgnoreCase)) continue;
            int a = t.IndexOf('"'), b = t.LastIndexOf('"');
            var name = b > a ? t[(a + 1)..b] : t[5..].Trim().Split(' ')[0];
            name = name.Split('/', '\\')[^1]; // beside the sheet, whatever path it was made with
            var dir = Path.GetDirectoryName(Path.GetFullPath(path))!;
            var data = Path.Combine(dir, name);
            if (!File.Exists(data)) data = Path.ChangeExtension(path, ".bin"); // renamed together, the sheet not edited
            return File.Exists(data) ? data : throw new ArgumentException($"The .cue names {name}, which isn't beside it. Put them in the same folder, or choose the .bin itself.");
        }
        throw new ArgumentException($"{Path.GetFileName(path)} names no disc image.");
    }

    static uint U32(byte[] d, int o) => BitConverter.ToUInt32(d, o);
    static ushort U16(byte[] d, int o) => BitConverter.ToUInt16(d, o);

    // ---- the CD image: 2048-byte data sectors, whatever the file wraps them in

    sealed class Cd
    {
        static ReadOnlySpan<byte> Sync => [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];
        readonly Stream _f;
        readonly int _stride = 2048, _skip;

        public Cd(Stream f, string name)
        {
            _f = f;
            var head = new byte[16];
            if (f.Length < 17 * 2048) throw new ArgumentException($"{name} is too small to be a disc image.");
            f.ReadExactly(head);
            if (head.AsSpan(0, 12).SequenceEqual(Sync))
            {
                _skip = head[15] == 2 ? 24 : 16; // mode 2 has a subheader
                var next = new byte[12];
                f.Position = 2352;
                f.ReadExactly(next);
                _stride = next.AsSpan().SequenceEqual(Sync) ? 2352 : 2448; // 2448: with subchannel data
            }
            var pvd = Read(16, 2048);
            if (pvd[0] != 1 || Encoding.ASCII.GetString(pvd, 1, 5) != "CD001") throw new ArgumentException($"{name} isn't a disc image this can read (a .cue, .bin or .iso of the game's disc).");
        }

        /// <summary>bytes from a sector on (offset may run past it).</summary>
        public byte[] Read(long sector, int bytes, int offset = 0)
        {
            sector += offset / 2048;
            offset %= 2048;
            var d = new byte[bytes];
            for (int at = 0; at < bytes; sector++, offset = 0)
            {
                int n = Math.Min(2048 - offset, bytes - at);
                _f.Position = sector * _stride + _skip + offset;
                _f.ReadExactly(d, at, n);
                at += n;
            }
            return d;
        }

        /// <summary>A file in the disc's root: its first sector.</summary>
        public uint? Find(string name)
        {
            var pvd = Read(16, 2048);
            var dir = Read(U32(pvd, 158), (int)Math.Min(U32(pvd, 166), 1 << 20));
            for (int i = 0; i < dir.Length;)
            {
                int len = dir[i];
                if (len == 0) { i = (i / 2048 + 1) * 2048; continue; } // records don't cross sectors
                if (string.Equals(Encoding.ASCII.GetString(dir, i + 33, dir[i + 32]).Split(';')[0], name, StringComparison.OrdinalIgnoreCase)) return U32(dir, i + 2);
                i += len;
            }
            return null;
        }
    }

    // ---- GT2.VOL

    sealed class Volume
    {
        readonly Cd _cd;
        readonly uint _at;
        readonly byte[] _table;
        readonly Dictionary<string, int> _files = new(StringComparer.OrdinalIgnoreCase);

        public Volume(Cd cd, uint at)
        {
            _cd = cd;
            _at = at;
            var head = cd.Read(at, 16);
            if (Encoding.ASCII.GetString(head, 0, 4) != "GTFS") throw new InvalidDataException("GT2.VOL has no GTFS header.");
            _table = cd.Read(at, 16 + 4 * U16(head, 8));
            var names = Entry(1);
            for (int i = 0; i + 32 <= names.Length; i += 32)
                if ((names[i + 6] & 1) == 0)
                    _files.TryAdd(Encoding.ASCII.GetString(names, i + 7, 25).TrimEnd('\0'), U16(names, i + 4));
        }

        byte[] Entry(int i)
        {
            uint a = U32(_table, 16 + 4 * i), b = U32(_table, 20 + 4 * i);
            long start = a & ~2047u, size = (b & ~2047u) - start - (a & 2047);
            if (size is < 0 or > 1 << 22) throw new InvalidDataException("A file in GT2.VOL has no sensible size.");
            return _cd.Read(_at + start / 2048, (int)size);
        }

        public byte[]? File(string name) => _files.TryGetValue(name, out int i) ? Entry(i) : null;
    }

    // ---- pan: GT2's (0 left .. 127 right, by sine) to the GT4 pan with the nearest balance, and the gain between them

    static readonly (int Pan, double Gain)[] Pans = Enumerable.Range(0, 128).Select(p =>
    {
        static double Side(int i) => i < 64 ? 127 : i == 64 ? 120 : i < 80 ? 175 - i : Math.Max(0, 254 - 2 * i);
        static double Sine(int i) => Math.Round(16384 * Math.Sin(i / 127.0 * Math.PI / 2)) / 16384;
        double l = Sine(127 - p), r = Sine(p), best = double.MaxValue, gain = 0;
        int pan = 0;
        for (int q = 0; q < 128; q++)
        {
            double a = Side(q) / 127, b = q == 0 ? 0 : Side(128 - q) / 127, e = Math.Abs(Math.Atan2(b, a) - Math.Atan2(r, l));
            if (e < best) (best, pan, gain) = (e, q, Hypot(l, r) / Hypot(a, b));
        }
        return (pan, gain);
    }).ToArray();
    static double Hypot(double a, double b) => Math.Sqrt(a * a + b * b);

    // ---- gtmseq.ins to a GT4 .ins

    sealed class Bank
    {
        const int Tables = 0x20, Programs = 0x80, VelocityMap = 0x1D8E, Header = 0x1E40; // within the header: the table block, and in it
        readonly byte[] _samples;
        readonly (int Addr, int Vol, int Center, int Pan, bool Reverb, byte Lo, byte Hi, byte Bend, ushort Adsr1, ushort Adsr2)[] _regions;
        readonly (int Vol, byte[] Regions)?[] _programs;
        /// <summary>1 / each program's loudest region: programs are written at full scale, and the songs' channels make up the difference.</summary>
        public readonly double[] Scale;

        public Bank(byte[] d)
        {
            if (Encoding.ASCII.GetString(d, 0, 4) != "INST") throw new InvalidDataException("gtmseq.ins is not an instrument bank.");
            _samples = d.AsSpan((int)U32(d, 0x14), (int)U32(d, 0x10)).ToArray();
            _regions = new (int, int, int, int, bool, byte, byte, byte, ushort, ushort)[U32(d, 0x18)];
            for (int i = 0, o = (int)U32(d, 0x1C); i < _regions.Length; i++, o += 20)
                _regions[i] = (U16(d, o) * 8, BitConverter.ToInt16(d, o + 2), U16(d, o + 4), d[o + 9], (d[o + 10] & 1) != 0,
                    d[o + 12], d[o + 13], Math.Max(d[o + 14], d[o + 15]), U16(d, o + 16), U16(d, o + 18));
            _programs = new (int, byte[])?[U32(d, 0x20)];
            for (int i = 0; i < _programs.Length; i++)
                if ((int)U32(d, (int)U32(d, 0x24) + 4 * i) is > 0 and var o)
                    _programs[i] = (BitConverter.ToInt16(d, o + 2), d.AsSpan(o + 4, d[o]).ToArray());
            Scale = [.. _programs.Select(p => 1 / Math.Max(1e-9, p?.Regions.Select(r => Level(p.Value.Vol, r)).DefaultIfEmpty().Max() ?? 0))];
        }

        double Level(int program, int region)
        {
            var r = _regions[region];
            double v = program / 16384.0 * r.Vol / 16384;
            return v * v * (r.Pan != 64 ? Pans[r.Pan].Gain / Pans[64].Gain : 1);
        }

        public byte[] Encode(HashSet<int>? only, int[] doubled)
        {
            var table = new List<byte>();
            void Short(int v) { table.Add((byte)v); table.Add((byte)(v >> 8)); }
            Short(_programs.Length - 1);
            table.AddRange(new byte[2 * _programs.Length]);
            while (table.Count % 16 != 0) table.Add(0);
            for (int i = 0; i < _programs.Length; i++)
            {
                bool used = _programs[i] is not null && only?.Contains(i) != false;
                table[2 + 2 * i] = (byte)(used ? table.Count : 0xFF);
                table[3 + 2 * i] = (byte)(used ? table.Count >> 8 : 0xFF);
                if (!used) continue;
                var (vol, regions) = _programs[i]!.Value;
                var tones = doubled.Contains(i) ? [.. regions, .. regions] : regions;
                if (tones.Length is 0 or > 128) throw new InvalidDataException("A GT2 program has no sensible size.");
                // every region whose keys hold the note sounds; level 127, centre, key base 0, bend 2, no LFO
                table.AddRange([(byte)(0x80 | (tones.Length - 1)), 127, 64, 0, 2, 0x7F, 0, 0]);
                foreach (var t in tones)
                {
                    var r = _regions[t];
                    int pitch = (int)Math.Round(r.Center / 16.0), center = (pitch + 8) / 16, unit = r.Addr / 16; // 1/16 semitones; 16-byte samples
                    table.AddRange([r.Lo, r.Hi, (byte)center, (byte)(sbyte)(center * 16 - pitch), (byte)(r.Reverb ? 0x80 : 0), (byte)(unit >> 16)]);
                    Short(unit); Short(r.Adsr1); Short(r.Adsr2);
                    table.AddRange([(byte)Math.Min(127, Math.Round(127 * Level(vol, t) * Scale[i])), (byte)(r.Pan != 64 ? Pans[r.Pan].Pan : 64), r.Bend, 0x7F]);
                }
            }
            if (table.Count > VelocityMap - Programs) throw new InvalidDataException("The GT2 bank is bigger than expected.");

            int samples = (_samples.Length + 63) / 64 * 64;
            var d = new byte[Header + samples];
            void Put(int at, uint v) => BitConverter.TryWriteBytes(d.AsSpan(at), v);
            "INST"u8.CopyTo(d);
            Put(0x08, Header); Put(0x10, (uint)samples); Put(0x14, Header);
            Put(Tables, 0x1E10); Put(0x24, (uint)samples);
            "SShd"u8.CopyTo(d.AsSpan(0x2C));
            Put(0x30, Programs); Put(0x34, VelocityMap);
            for (int i = 2; i < 27; i++) Put(0x30 + 4 * i, 0xFFFFFFFF); // no other tables; slot 27 = 0: 16-byte sample units
            table.CopyTo(d, Tables + Programs);
            for (int i = 0; i < 128; i++) d[Tables + VelocityMap + 2 + i] = (byte)i; // velocity as it is
            _samples.CopyTo(d, Header);
            return d;
        }
    }

    // ---- a SEQG song to a GT4 sequence ("Sssq": 480 ticks a beat)

    sealed class Song
    {
        enum Kind { Note, Bend, Loop, Program, Volume, Pan }
        readonly record struct Event(int Time, Kind Kind, int A, int B = 0, int Length = 0);

        const int Ticks = 4;   // GT4 ticks to one of GT2's
        const int Lead = 160;  // the channels are set up before the first note
        readonly uint _tempo;
        readonly List<Event>?[] _tracks = new List<Event>?[16];
        readonly int _loop, _end;
        public readonly HashSet<int> Programs = [];

        public Song(byte[] d)
        {
            if (Encoding.ASCII.GetString(d, 0, 4) != "SEQG") throw new InvalidDataException("Not a GT2 song.");
            _tempo = U32(d, 16);
            for (int t = 0; t < 16; t++)
                if (U32(d, 20 + 4 * t) is > 0 and var o)
                {
                    _tracks[t] = Track(d, (int)o, out int end);
                    if (t == 0) _end = end;
                }
            _loop = _tracks[0]!.First(e => e.Kind == Kind.Loop).Time; // every track holds the same loop
            foreach (var t in _tracks)
                if (t is not null && t.Any(e => e.Kind == Kind.Note))
                    Programs.UnionWith(t.Where(e => e.Kind == Kind.Program).Select(e => e.A));
        }

        static int Number(byte[] d, ref int p)
        {
            int v = 0;
            byte b;
            do { b = d[p++]; v = v << 7 | b & 127; } while (b >= 128);
            return v;
        }

        static List<Event> Track(byte[] d, int p, out int end)
        {
            var list = new List<Event>();
            int t = Number(d, ref p);
            while (true)
            {
                int b = d[p++];
                if (b >= 128) { int v = d[p++]; list.Add(new(t, Kind.Note, b & 127, v, Number(d, ref p))); }
                else if (b >= 64) list.Add(new(t, Kind.Bend, ((b & 63) << 8 | d[p++]) - 0x2000));
                else if (b >= 32) list.Add(new(t, Kind.Loop, b & 31));
                else if (b == 0) { end = t; return list; }
                else if (b == 1) list.Add(new(t, Kind.Loop, d[p++]));
                else if (b is 3 or 4 or 5) list.Add(new(t, b == 3 ? Kind.Program : b == 4 ? Kind.Volume : Kind.Pan, d[p++]));
                else if (b == 6) p += 3; // tempo: the header's
                t += Number(d, ref p);
            }
        }

        public byte[] Encode(Bank bank, double gain, int[] doubled)
        {
            var events = new List<(int Time, int Order, byte[] Data)>();
            void Add(int time, int order, params byte[] data) => events.Add((time, order, data));
            int tempo = (int)Math.Round(_tempo / (double)Ticks);
            Add(0, 0, 0xFF, 0x51, 3, (byte)(tempo >> 16), (byte)(tempo >> 8), (byte)tempo);
            for (int t = 0; t < 16; t++)
            {
                var track = _tracks[t];
                if (track is null || !track.Any(e => e.Kind == Kind.Note)) continue;
                int loudest = track.Where(e => e.Kind == Kind.Note).Max(e => e.B), program = track.First(e => e.Kind == Kind.Program).A, vol = 127, pan = 64;
                foreach (var e in track.TakeWhile(e => e.Time == 0))
                    if (e.Kind == Kind.Volume) vol = e.A; else if (e.Kind == Kind.Pan) pan = e.A;
                double scale = gain * (loudest / 127.0) * (loudest / 127.0) / bank.Scale[program] / (doubled.Contains(program) ? 2 : 1);
                (byte Vol, byte Pan) Level() => ((byte)Math.Clamp(Math.Round(127 * (vol / 127.0) * (vol / 127.0) * Pans[pan].Gain * scale), 0, 127), (byte)Pans[pan].Pan);

                var last = Level();
                int at = t * 9 + 1;
                byte cc = (byte)(0xB0 | t), bend = (byte)(0xE0 | t), key = (byte)(0x90 | t);
                Add(at, 1, (byte)(0xC0 | t), (byte)program);
                Add(at + 1, 1, cc, 7, last.Vol);
                Add(at + 2, 1, cc, 10, last.Pan);
                Add(at + 3, 1, cc, 11, 127);
                Add(at + 4, 1, cc, 1, 0);
                Add(at + 5, 1, bend, 64);
                foreach (var e in track)
                {
                    if (e.Time == 0) continue;
                    int time = e.Time * Ticks + Lead;
                    if (e.Kind == Kind.Bend) Add(time, 2, bend, (byte)Math.Clamp(64 + Math.Round(e.A / 128.0), 0, 127));
                    if (e.Kind is not (Kind.Volume or Kind.Pan)) continue;
                    if (e.Kind == Kind.Volume) vol = e.A; else pan = e.A;
                    var now = Level();
                    if (now.Vol != last.Vol) Add(time, 2, cc, 7, now.Vol);
                    if (now.Pan != last.Pan) Add(time, 2, cc, 10, now.Pan);
                    last = now;
                }
                foreach (var notes in track.Where(e => e.Kind == Kind.Note).GroupBy(e => e.A)) // in the order the keys first sound
                {
                    var n = notes.OrderBy(e => e.Time).ThenBy(e => e.B).ThenBy(e => e.Length).ToList();
                    for (int i = 0; i < n.Count; i++)
                    {
                        int on = n[i].Time * Ticks, off = (int)((n[i].Time + Math.Max(.25, n[i].Length)) * Ticks);
                        if (i + 1 < n.Count) off = Math.Min(off, n[i + 1].Time * Ticks); // one voice a key
                        off = Math.Max(on + 1, Math.Min(off, _end * Ticks - 2));
                        double v = n[i].B / (double)loudest;
                        Add(on + Lead, 4, key, (byte)n[i].A, (byte)Math.Max(1, Math.Round(127 * (v * v))));
                        Add(off + Lead, 3, key, (byte)n[i].A, 0);
                    }
                }
            }
            Add(_loop * Ticks + Lead, 0, 0xB0, 99, 20); // loop start and end
            Add(_end * Ticks + Lead, 5, 0xB0, 99, 30);
            Add(_end * Ticks + Lead + 480, 9, 0xFF, 0x2F, 0);

            var sorted = events.OrderBy(e => e.Time).ThenBy(e => e.Order).ToList(); // a stable sort
            var o = new List<byte> { 0 };
            int status = -1;
            for (int i = 0; i < sorted.Count; i++)
            {
                var data = sorted[i].Data;
                o.AddRange(data[0] == status && data[0] != 0xFF ? data[1..] : data);
                status = data[0];
                if (i + 1 < sorted.Count) Delta(o, sorted[i + 1].Time - sorted[i].Time);
            }
            return [.. o];
        }

        static void Delta(List<byte> o, int v)
        {
            for (int s = 28; s > 0; s -= 7)
                if (v >> s != 0) o.Add((byte)(0x80 | v >> s & 127));
            o.Add((byte)(v & 127));
        }
    }

    /// <summary>Songs to a .sqt: "Ssqt", the last song's number, their offsets, then each "Sssq".</summary>
    static byte[] Pack(List<byte[]> songs)
    {
        var d = new MemoryStream();
        var w = new BinaryWriter(d);
        w.Write("Ssqt"u8);
        w.Write(songs.Count - 1);
        d.Position += 4 * songs.Count;
        for (int i = 0; i < songs.Count; i++)
        {
            while (d.Position % 4 != 0) w.Write((byte)0);
            int at = (int)d.Position;
            d.Position = 8 + 4 * i;
            w.Write(at);
            d.Position = at;
            w.Write("Sssq"u8);
            w.Write(480);
            w.Write(songs[i]);
        }
        return d.ToArray();
    }
}
