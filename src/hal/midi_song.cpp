// A MIDI file as one of the game's menu songs (src/hal/music_pack.cpp plays it).
//
// The notes become a .sqt sequence, which is close to MIDI itself: the same note, controller and
// program events on 16 channels, with loop marks. The instruments come from a DLS set, the General
// MIDI one Windows keeps for its own MIDI player: only the samples the song uses, as PS2 ADPCM, in
// an .ins bank.
//
// What differs, and is worked out here:
// - MIDI squares volume, expression and velocity; GT4 multiplies them as they are.
// - the sequencer has no sustain pedal: the notes are written longer instead.
// - loops in sound RAM start and end on blocks of 28 samples, so each sample is stretched by up to
//   a few percent until its loop does, and its tuning says so.
// - songs are brought to about the loudness of the game's own.
#include "hal/midi_song.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>
#include <tuple>

namespace
{
using Bytes = std::vector<uint8_t>;

constexpr double kTicks = 960;     // .sqt ticks a second: 480 a beat at 120 bpm, whatever the MIDI's tempo
constexpr int kLead = 160;         // ticks for the channels to be set up before the first note
constexpr int kVoices = 38;        // of the game's 46; the rest are for menu sounds and ringing notes
constexpr double kLoudness = 0.20; // the level songs are brought to, as Loudness() measures it
constexpr double kPi = 3.14159265358979;

struct Bad : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// ---- reading

struct Reader
{
    const uint8_t* d;
    size_t at, end;
    bool More() const { return at < end; }
    size_t Left() const { return at < end ? end - at : 0; }
    uint8_t U8()
    {
        if (at >= end)
            throw Bad("it is cut short");
        return d[at++];
    }
    uint32_t Be(int n)
    {
        uint32_t v = 0;
        while (n--)
            v = v << 8 | U8();
        return v;
    }
    uint32_t Le(int n)
    {
        uint32_t v = 0;
        for (int i = 0; i < n; i++)
            v |= uint32_t(U8()) << 8 * i;
        return v;
    }
    uint32_t Num()
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; i++)
        {
            const uint8_t b = U8();
            v = v << 7 | (b & 127);
            if (b < 128)
                break;
        }
        return v;
    }
    Reader Sub(size_t n)
    {
        const Reader r{ d, at, at + std::min(n, Left()) };
        at = r.end;
        return r;
    }
    bool Is(const char* tag) const { return Left() >= 4 && !memcmp(d + at, tag, 4); }
};

// ---- the instrument set (DLS level 1)

struct Region
{
    int lo = 0, hi = 127, group = 0, unity = 60, fine = 0, wave = -1;
    double gain = 1; // amplitude
    bool sampleInfo = false, loops = false;
    uint32_t loopStart = 0, loopLength = 0;
    double attack = 0, decay = 0, release = 0; // seconds; decay and release: to fall 96 dB
    double decayByKey = 0;                     // cents, at key 128
    double sustain = 1, pan = 0;               // amplitude; -0.5..0.5
};
struct Instrument
{
    uint32_t bank = 0, program = 0; // bank bit 31: a drum kit
    std::vector<Region> regions;
};
struct Wave
{
    int rate = 0;
    const uint8_t* pcm = nullptr;
    uint32_t count = 0; // 16-bit mono samples
    Region info;        // its own pitch and loop, for regions without theirs
};
struct Set
{
    std::vector<Instrument> instruments;
    std::vector<Wave> waves;
};

template <class F>
void Chunks(Reader r, F&& f)
{
    while (r.Left() >= 8)
    {
        std::string id(reinterpret_cast<const char*>(r.d + r.at), 4);
        r.at += 4;
        const uint32_t n = r.Le(4);
        Reader body = r.Sub(n);
        if (n & 1 && r.More())
            r.at++;
        if (id == "LIST" || id == "RIFF")
        {
            if (body.Left() < 4)
                continue;
            id.assign(reinterpret_cast<const char*>(body.d + body.at), 4);
            body.at += 4;
        }
        f(id, body);
    }
}

double Seconds(int32_t timecents)
{
    return timecents == INT32_MIN ? 0 : std::min(100.0, std::exp2(timecents / 65536.0 / 1200));
}

void ReadSample(Reader r, Region& to)
{
    const size_t start = r.at;
    const uint32_t size = r.Le(4);
    to.sampleInfo = true;
    to.unity = int(r.Le(2));
    to.fine = int16_t(r.Le(2));
    to.gain = std::pow(10, std::min(0.0, int32_t(r.Le(4)) / 655360.0) / 20);
    r.Le(4);
    to.loops = false;
    if (r.Le(4))
    {
        r.at = start + size;
        r.Le(4), r.Le(4);
        to.loopStart = r.Le(4);
        to.loopLength = r.Le(4);
        to.loops = to.loopLength >= 8 && to.loopLength < 1 << 24;
    }
}

void ReadArticulation(Reader lists, Region& to)
{
    Chunks(lists, [&](const std::string& id, Reader r) {
        if (id != "art1")
            return;
        const size_t start = r.at;
        const uint32_t header = r.Le(4), count = r.Le(4);
        r.at = start + header;
        for (uint32_t i = 0; i < count && r.Left() >= 12; i++)
        {
            const uint32_t source = r.Le(2), control = r.Le(2), what = r.Le(2);
            r.Le(2);
            const int32_t v = int32_t(r.Le(4));
            if (source == 3 && !control && what == 0x207) // the decay, by key
                to.decayByKey = v / 65536.0;
            if (source || control)
                continue;
            switch (what)
            {
            case 0x004: to.pan = std::clamp(v / 65536.0 / 1000, -0.5, 0.5); break;
            case 0x206: to.attack = Seconds(v); break;
            case 0x207: to.decay = Seconds(v); break;
            case 0x209: to.release = Seconds(v); break;
            case 0x20A: to.sustain = std::pow(10, -96 * (1 - std::clamp(v / 65536.0 / 1000, 0.0, 1.0)) / 20); break;
            }
        }
    });
}

Wave ReadWave(Reader body)
{
    Wave w;
    bool plain = false;
    Chunks(body, [&](const std::string& part, Reader p) {
        if (part == "fmt ")
        {
            const uint32_t format = p.Le(2), channels = p.Le(2);
            w.rate = int(p.Le(4));
            p.Le(4), p.Le(2);
            plain = p.Le(2) == 16 && format == 1 && channels == 1 && w.rate >= 4000 && w.rate <= 96000;
        }
        else if (part == "data")
            w.pcm = p.d + p.at, w.count = uint32_t(p.Left() / 2);
        else if (part == "wsmp")
            ReadSample(p, w.info);
    });
    if (!plain)
        w.count = 0;
    return w;
}

Region ReadRegion(Reader r, const Region& common)
{
    Region g = common;
    Chunks(r, [&](const std::string& part, Reader x) {
        if (part == "rgnh")
        {
            g.lo = int(x.Le(2)), g.hi = int(x.Le(2));
            x.Le(4), x.Le(2);
            g.group = int(x.Le(2));
        }
        else if (part == "wsmp")
            ReadSample(x, g);
        else if (part == "wlnk")
            x.Le(4), x.Le(4), g.wave = int(x.Le(4));
        else if (part == "lart")
        {
            // a region's own settings replace the instrument's
            g.attack = g.decay = g.decayByKey = g.release = g.pan = 0;
            g.sustain = 1;
            ReadArticulation(x, g);
        }
    });
    return g;
}

Instrument ReadInstrument(Reader r)
{
    Instrument i;
    Region common;
    Chunks(r, [&](const std::string& part, Reader p) {
        if (part == "insh")
            p.Le(4), i.bank = p.Le(4), i.program = p.Le(4);
        else if (part == "lart")
            ReadArticulation(p, common);
    });
    Chunks(r, [&](const std::string& part, Reader p) {
        if (part == "lrgn")
            Chunks(p, [&](const std::string&, Reader rgn) { i.regions.push_back(ReadRegion(rgn, common)); });
    });
    return i;
}

Set ReadSet(const Bytes& file)
{
    Set set;
    std::vector<uint32_t> offsets;
    std::map<uint32_t, int> at; // offset in the wave pool -> wave
    Chunks({ file.data(), 0, file.size() }, [&](const std::string& root, Reader dls) {
        if (root != "DLS ")
            throw Bad("gm.dls is not an instrument set");
        Chunks(dls, [&](const std::string& id, Reader r) {
            if (id == "ptbl")
            {
                const size_t start = r.at;
                const uint32_t header = r.Le(4), count = r.Le(4);
                r.at = start + header;
                for (uint32_t i = 0; i < count; i++)
                    offsets.push_back(r.Le(4));
            }
            else if (id == "wvpl")
            {
                const size_t start = r.at;
                while (r.Left() >= 12)
                {
                    const uint32_t here = uint32_t(r.at - start);
                    r.at += 4;
                    const uint32_t n = r.Le(4);
                    Reader body = r.Sub(n);
                    if (n & 1 && r.More())
                        r.at++;
                    body.at += 4;
                    at[here] = int(set.waves.size());
                    set.waves.push_back(ReadWave(body));
                }
            }
            else if (id == "lins")
                Chunks(r, [&](const std::string&, Reader ins) { set.instruments.push_back(ReadInstrument(ins)); });
        });
    });
    for (Instrument& i : set.instruments)
        for (Region& g : i.regions)
        {
            const auto w = g.wave >= 0 && g.wave < int(offsets.size()) ? at.find(offsets[g.wave]) : at.end();
            g.wave = w == at.end() || !set.waves[w->second].count ? -1 : w->second;
            if (g.wave < 0)
                continue;
            const Wave& wave = set.waves[g.wave];
            if (!g.sampleInfo)
                g.unity = wave.info.unity, g.fine = wave.info.fine, g.gain = wave.info.gain, g.loops = wave.info.loops,
                g.loopStart = wave.info.loopStart, g.loopLength = wave.info.loopLength;
            if (uint64_t(g.loopStart) + g.loopLength > wave.count)
                g.loops = false;
        }
    if (set.instruments.empty())
        throw Bad("gm.dls has no instruments");
    return set;
}

const Instrument* Find(const Set& set, bool drums, uint32_t bank, uint32_t program)
{
    // the one asked for, the plain one, for drums the kit's family, the first
    const std::pair<uint32_t, uint32_t> tries[] = { { drums ? 0 : bank, program }, { 0, program }, { 0, drums ? program & ~7u : program }, { 0, 0 } };
    for (const auto& [b, p] : tries)
        for (const Instrument& i : set.instruments)
            if (i.bank == (b | (drums ? 0x80000000u : 0)) && i.program == p)
                return &i;
    return nullptr;
}

// ---- the MIDI file

enum class Kind
{
    NoteOn,
    NoteOff,
    Control,
    Program,
    Bend,
};
struct Event
{
    int64_t time; // MIDI ticks, then .sqt ticks
    Kind kind;
    uint8_t channel, a, b;
};
struct Midi
{
    std::vector<Event> events;
    int end = 0;                      // .sqt ticks
    int loopStart = -1, loopEnd = -1; // where the file marks them
};

Midi ReadMidi(const Bytes& file)
{
    Reader r{ file.data(), 0, file.size() };
    if (r.Is("RIFF") && file.size() > 20) // .rmi: the same in a wrapper
        r.at = 20;
    if (!r.Is("MThd"))
        throw Bad("it is not a MIDI file");
    r.at += 4;
    Reader head = r.Sub(r.Be(4));
    const uint32_t format = head.Be(2);
    head.Be(2); // tracks: there are as many as there are
    const uint32_t division = head.Be(2);
    if (!division)
        throw Bad("its timing makes no sense");

    Midi m;
    std::vector<std::pair<int64_t, uint32_t>> tempos;
    int64_t end = 0, loopStart = -1, loopEnd = -1;
    while (r.Left() >= 8)
    {
        const bool track = r.Is("MTrk");
        r.at += 4;
        Reader k = r.Sub(r.Be(4));
        if (!track)
            continue;
        int64_t time = 0;
        uint8_t status = 0;
        while (k.More())
        {
            time += k.Num();
            uint8_t b = k.U8();
            if (b == 0xFF)
            {
                const uint8_t type = k.U8();
                Reader x = k.Sub(k.Num());
                if (type == 0x2F)
                    break;
                if (type == 0x51 && x.Left() >= 3)
                    tempos.push_back({ time, std::max(1u, x.Be(3)) });
                if (type == 6 || type == 1)
                {
                    std::string s(reinterpret_cast<const char*>(x.d + x.at), x.Left());
                    for (char& c : s)
                        c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
                    if (s == "loopstart")
                        loopStart = time;
                    if (s == "loopend")
                        loopEnd = time;
                }
                continue;
            }
            if (b == 0xF0 || b == 0xF7)
            {
                k.Sub(k.Num());
                continue;
            }
            if (b >= 0xF0)
                continue;
            if (b >= 0x80)
                status = b, b = k.U8();
            else if (!status)
                throw Bad("it is damaged");
            const uint8_t ch = status & 15, a = b & 127;
            switch (status >> 4)
            {
            case 0x8:
                k.U8();
                m.events.push_back({ time, Kind::NoteOff, ch, a, 0 });
                break;
            case 0x9:
            {
                const uint8_t v = k.U8() & 127;
                m.events.push_back({ time, v ? Kind::NoteOn : Kind::NoteOff, ch, a, v });
                break;
            }
            case 0xA: k.U8(); break;
            case 0xB:
            {
                const uint8_t v = k.U8() & 127;
                if (a == 111 && loopStart < 0) // RPG Maker's loop mark
                    loopStart = time;
                m.events.push_back({ time, Kind::Control, ch, a, v });
                break;
            }
            case 0xC: m.events.push_back({ time, Kind::Program, ch, a, 0 }); break;
            case 0xE: m.events.push_back({ time, Kind::Bend, ch, a, uint8_t(k.U8() & 127) }); break;
            }
        }
        end = std::max(end, time);
        if (format == 2) // songs one after another: the first
            break;
    }

    // MIDI ticks to .sqt ticks through the tempo changes
    std::stable_sort(tempos.begin(), tempos.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    struct Span
    {
        int64_t from;
        double at, each;
    };
    std::vector<Span> spans;
    if (division & 0x8000) // frames a second, and ticks a frame
        spans.push_back({ 0, 0, kTicks / ((256 - (division >> 8)) * double(std::max(1u, division & 255))) });
    else
    {
        spans.push_back({ 0, 0, 0.5 * kTicks / division });
        for (const auto& [time, us] : tempos)
        {
            const Span l = spans.back();
            spans.push_back({ time, l.at + double(time - l.from) * l.each, us / 1e6 * kTicks / division });
        }
    }
    const auto convert = [&](int64_t t) {
        const auto s = std::upper_bound(spans.begin(), spans.end(), t, [](int64_t v, const Span& x) { return v < x.from; }) - 1;
        const double at = s->at + double(t - s->from) * s->each;
        if (at > kTicks * 3600 * 2)
            throw Bad("it is hours long");
        return int(std::lround(at));
    };
    std::stable_sort(m.events.begin(), m.events.end(), [](const Event& x, const Event& y) { return x.time < y.time; });
    for (Event& e : m.events)
        e.time = convert(e.time);
    m.end = convert(end);
    if (loopStart >= 0)
        m.loopStart = convert(loopStart);
    if (loopEnd > loopStart)
        m.loopEnd = convert(loopEnd);
    return m;
}

// ---- the song: notes with lengths, and what the channels do meanwhile

struct Note
{
    int start, end, channel, key, velocity, program, region;
};
struct Change
{
    int time, channel;
    char what; // v volume, x expression, p pan, b bend, i instrument
    int value;
};
struct Program
{
    const Instrument* instrument;
    int bend;         // semitones
    double scale = 1; // its loudest tone's level
};
struct Song
{
    std::vector<Note> notes;
    std::vector<Change> changes;
    std::vector<Program> programs;
    int start = 0, end = 0, loopStart = 0;
};

Song Arrange(const Midi& m, const Set& set)
{
    Song s;
    struct Channel
    {
        int msb = 0, lsb = 0, program = 0, rpn = 0x3FFF, range = 2, current = -1;
        bool pedal = false;
        std::array<int, 128> on; // the key's sounding note
        std::vector<int> held;   // let go, but the pedal holds them
    };
    std::array<Channel, 16> channels;
    for (Channel& c : channels)
        c.on.fill(-1);
    const auto program = [&](int ch) {
        const Channel& c = channels[ch];
        const bool drums = ch == 9 || c.msb == 127; // 127: a drum kit in Yamaha's XG
        const Instrument* i = Find(set, drums, uint32_t(c.msb << 8 | c.lsb), uint32_t(c.program));
        if (!i)
            return -1;
        for (size_t n = 0; n < s.programs.size(); n++)
            if (s.programs[n].instrument == i && s.programs[n].bend == c.range)
                return int(n);
        if (s.programs.size() == 127)
            return 0;
        s.programs.push_back({ i, c.range });
        return int(s.programs.size() - 1);
    };
    const auto stop = [&](int n, int time) { s.notes[n].end = std::min(s.notes[n].end, std::max(time, s.notes[n].start + 1)); };
    const auto release = [&](Channel& c, int time) {
        for (const int n : c.held)
            stop(n, time);
        c.held.clear();
    };
    const auto silence = [&](Channel& c, int time) {
        for (int& n : c.on)
            if (n >= 0)
                stop(n, time), n = -1;
        release(c, time);
    };

    for (const Event& e : m.events)
    {
        const int t = int(e.time), ch = e.channel;
        Channel& c = channels[ch];
        switch (e.kind)
        {
        case Kind::NoteOn:
        {
            const int p = program(ch);
            if (p < 0)
                break;
            const std::vector<Region>& regions = s.programs[p].instrument->regions;
            const auto g = std::find_if(regions.begin(), regions.end(), [&](const Region& x) { return x.lo <= e.a && e.a <= x.hi && x.wave >= 0; });
            if (g == regions.end())
                break;
            if (p != c.current)
                s.changes.push_back({ t, ch, 'i', c.current = p });
            // a note off stops the key's every voice: one at a time
            if (c.on[e.a] >= 0)
                stop(c.on[e.a], t);
            std::erase_if(c.held, [&](int n) {
                if (s.notes[n].key != e.a)
                    return false;
                stop(n, t);
                return true;
            });
            if (g->group) // a closed hi-hat stops an open one
                for (int& n : c.on)
                    if (n >= 0 && s.notes[n].program == p && s.notes[n].start < t && regions[s.notes[n].region].group == g->group)
                        stop(n, t), n = -1;
            c.on[e.a] = int(s.notes.size());
            s.notes.push_back({ t, INT_MAX, ch, e.a, e.b, p, int(g - regions.begin()) });
            break;
        }
        case Kind::NoteOff:
            if (const int n = c.on[e.a]; n >= 0)
            {
                const Instrument& i = *s.programs[s.notes[n].program].instrument;
                if (i.bank >> 31 && !i.regions[s.notes[n].region].loops)
                    break; // drums play out: the key's next hit or the sample's end stops them
                c.on[e.a] = -1;
                if (c.pedal)
                    c.held.push_back(n);
                else
                    stop(n, t);
            }
            break;
        case Kind::Program: c.program = e.a; break;
        case Kind::Bend: s.changes.push_back({ t, ch, 'b', std::clamp(int(std::lround((e.b << 7 | e.a) / 128.0)), 0, 127) }); break;
        case Kind::Control:
            switch (e.a)
            {
            case 0: c.msb = e.b; break;
            case 32: c.lsb = e.b; break;
            case 6:
                if (c.rpn == 0)
                    c.range = std::clamp(int(e.b), 1, 24);
                break;
            case 7: s.changes.push_back({ t, ch, 'v', e.b }); break;
            case 10: s.changes.push_back({ t, ch, 'p', e.b }); break;
            case 11: s.changes.push_back({ t, ch, 'x', e.b }); break;
            case 64:
                c.pedal = e.b >= 64;
                if (!c.pedal)
                    release(c, t);
                break;
            case 98:
            case 99: c.rpn = 0x3FFF; break;
            case 100: c.rpn = (c.rpn & 0x3F80) | e.b; break;
            case 101: c.rpn = (c.rpn & 127) | e.b << 7; break;
            case 121:
                c.pedal = false;
                release(c, t);
                s.changes.push_back({ t, ch, 'x', 127 });
                s.changes.push_back({ t, ch, 'b', 64 });
                break;
            case 120:
            case 123: silence(c, t); break;
            }
            break;
        }
    }
    if (s.notes.empty())
        throw Bad("it has no notes to play");

    // the length: to the end of the file, but no long silence after the last note
    int last = 0;
    for (const Note& n : s.notes)
        last = std::max(last, n.end == INT_MAX ? n.start + int(kTicks / 2) : n.end);
    s.start = s.notes.front().start;
    s.end = std::clamp(m.end, last, last + int(2 * kTicks));
    if (m.loopEnd > s.start)
        s.end = std::min(s.end, m.loopEnd);
    s.loopStart = m.loopStart > s.start && m.loopStart < s.end - int(2 * kTicks) ? m.loopStart : s.start;
    return s;
}

// Notes end by the song's end, play out their sample at most, and never need more voices than there are
void Fit(Song& s, const Set& set)
{
    std::erase_if(s.notes, [&](const Note& n) { return n.start >= s.end - 2; });
    std::vector<int> sounding;
    for (size_t i = 0; i < s.notes.size(); i++)
    {
        Note& n = s.notes[i];
        const Region& g = s.programs[n.program].instrument->regions[n.region];
        const Wave& w = set.waves[g.wave];
        int64_t end = std::min(n.end, s.end - 1);
        if (!g.loops)
            end = std::min<int64_t>(end, n.start + 2 + int64_t(w.count * std::exp2((g.unity - n.key) / 12.0) / w.rate * kTicks));
        n.end = int(std::max<int64_t>(end, n.start + 1));
        // a little longer than held, for the release
        std::erase_if(sounding, [&](int o) { return s.notes[o].end + int(kTicks / 10) <= n.start; });
        if (sounding.size() >= size_t(kVoices))
        {
            const auto oldest = std::min_element(sounding.begin(), sounding.end(), [&](int a, int b) { return s.notes[a].start < s.notes[b].start; });
            s.notes[*oldest].end = std::max(s.notes[*oldest].start + 1, std::min(s.notes[*oldest].end, n.start));
            sounding.erase(oldest);
        }
        sounding.push_back(int(i));
    }
}

// ---- samples

struct Sample
{
    uint32_t at = 0;  // in the bank
    double rate = 0;  // after the stretch
    double peak = 1;  // of the original: the copy is at full scale
    double power = 0; // the mean square of the copy, weighted as the ear does
};

// PS2 ADPCM: 28 samples to 16 bytes, with the best of 5 predictors and the shifts that suit them
void Encode(const std::vector<double>& pcm, size_t loopBlock, bool loops, Bytes& out)
{
    static constexpr double kFilter[5][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
    double h1 = 0, h2 = 0;
    const size_t blocks = pcm.size() / 28;
    for (size_t b = 0; b < blocks; b++)
    {
        const double* x = pcm.data() + b * 28;
        double best = 1e30, b1 = 0, b2 = 0;
        uint8_t block[16] = {};
        for (int f = 0; f < 5; f++)
        {
            const double f1 = kFilter[f][0] / 64, f2 = kFilter[f][1] / 64;
            double top = 0, p1 = h1, p2 = h2;
            for (int i = 0; i < 28; i++)
            {
                top = std::max(top, std::abs(x[i] - p1 * f1 - p2 * f2));
                p2 = p1, p1 = x[i];
            }
            int guess = 12;
            while (guess > 0 && top > 7.0 * (4096 >> guess))
                guess--;
            for (int shift = std::max(0, guess - 1); shift <= std::min(12, guess + 1); shift++)
            {
                const int unit = 4096 >> shift;
                uint8_t d[16] = { uint8_t(f << 4 | shift) };
                double e = 0;
                p1 = h1, p2 = h2;
                for (int i = 0; i < 28 && e < best; i++)
                {
                    const double guessed = p1 * f1 + p2 * f2;
                    const int q = int(std::clamp(std::round((x[i] - guessed) / unit), -8.0, 7.0));
                    const double y = std::clamp(std::floor(q * unit + guessed + 0.5), -32768.0, 32767.0);
                    e += (y - x[i]) * (y - x[i]);
                    d[2 + i / 2] |= uint8_t((q & 15) << (i & 1) * 4);
                    p2 = p1, p1 = y;
                }
                if (e < best)
                    best = e, b1 = p1, b2 = p2, memcpy(block, d, 16);
            }
        }
        h1 = b1, h2 = b2;
        block[1] = uint8_t((loops && b == loopBlock ? 4 : 0) | (b + 1 == blocks ? (loops ? 3 : 1) : 0));
        out.insert(out.end(), block, block + 16);
    }
}

Sample AddSample(const Wave& w, const Region& g, Bytes& bank)
{
    const auto pcm = [&](int64_t i) { return i < 0 || i >= int64_t(w.count) ? 0.0 : double(int16_t(w.pcm[2 * i] | w.pcm[2 * i + 1] << 8)); };
    Sample s;
    std::vector<double> x;
    size_t loopBlock = 0;
    if (!g.loops)
    {
        x.resize((size_t(w.count) + 27) / 28 * 28);
        for (size_t i = 0; i < w.count; i++)
            x[i] = pcm(int64_t(i));
        s.rate = w.rate;
    }
    else
    {
        // the loop, once or several times over, as a whole number of blocks: a small stretch, and
        // one that lands near the bank's tuning steps (1/16 semitone)
        double ratio = 1, least = 1e30;
        int blocks = 1;
        for (int turns = 1; turns <= 32; turns++)
            for (int b = std::max(1, int(turns * g.loopLength / 28)), to = b + 1; b <= to; b++)
            {
                const double r = 28.0 * b / (double(turns) * g.loopLength), octaves = std::log2(r);
                const double steps = 192 * std::log2(r * w.rate / 44100) + 16 * g.fine / 100.0;
                const double cost = std::abs(steps - std::round(steps)) * 6.25 + std::abs(octaves) * (r < 1 ? 80 : 40) + b * 0.02;
                if (cost < least)
                    least = cost, ratio = r, blocks = b;
            }
        const double start = g.loopStart * ratio;
        loopBlock = size_t(std::ceil(start / 28));
        const double pad = double(loopBlock) * 28 - start, cut = std::min(1.0, ratio);
        const int64_t loopEnd = int64_t(g.loopStart) + g.loopLength;
        const auto looped = [&](int64_t i) { return pcm(i < loopEnd ? i : g.loopStart + (i - g.loopStart) % int64_t(g.loopLength)); };
        x.resize((loopBlock + size_t(blocks)) * 28);
        for (size_t i = 0; i < x.size(); i++)
        {
            const double at = (double(i) - pad) / ratio;
            if (at < 0)
                continue;
            const int64_t base = int64_t(std::floor(at));
            double sum = 0, weight = 0;
            for (int64_t k = base - 7; k <= base + 8; k++)
            {
                const double d = at - double(k), a = kPi * d * cut;
                const double c = (std::abs(a) < 1e-9 ? 1 : std::sin(a) / a) * (0.5 + 0.5 * std::cos(kPi * d / 8.5));
                sum += c * looped(k), weight += c;
            }
            x[i] = sum / weight;
        }
        s.rate = w.rate * ratio;
    }
    double top = 1;
    for (const double v : x)
        top = std::max(top, std::abs(v));
    s.peak = top / 31000;
    for (double& v : x)
        v /= s.peak;

    // the level: bass counts for less to the ear
    const double pole = std::exp(-2 * kPi * 150 / s.rate);
    double low = 0, sum = 0;
    const size_t from = g.loops ? loopBlock * 28 : 0, to = g.loops ? x.size() : std::min(x.size(), size_t(s.rate * 0.4));
    for (size_t i = from; i < to; i++)
    {
        const double v = x[i] / 32768;
        low = low * pole + v * (1 - pole);
        sum += (v - low) * (v - low);
    }
    s.power = to > from ? sum / double(to - from) : 0;

    s.at = uint32_t(bank.size());
    Encode(x, loopBlock, g.loops, bank);
    return s;
}

// ---- envelopes

struct Envelope
{
    uint16_t a1, a2;  // the sound chip's two registers
    double decay = 0; // seconds to 1/e while held, 0 for none
};

Envelope MakeEnvelope(const Region& g, int key)
{
    constexpr double kRate = 48000, kDown = 11.05; // 96 dB in time constants
    // the shift and step for a time: 2^(shift + 4) / step samples
    const auto fine = [](double seconds, int fullStep) {
        std::pair<int, int> r;
        double best = 1e30;
        for (int shift = 0; shift < 31; shift++)
            for (int step = 0; step < 4; step++)
                if (const double off = std::abs(std::log(std::exp2(shift + 4) / (fullStep - step) / (seconds * kRate))); off < best)
                    best = off, r = { shift, step };
        return r;
    };
    // the shift alone, where the chip has no more: 2^(shift + 1) samples
    const auto coarse = [](double seconds, int top) { return std::clamp(int(std::lround(std::log2(seconds * kRate))) - 1, 0, top); };

    const double decay = std::max(0.001, g.decay * std::exp2(g.decayByKey * key / 128 / 1200) / kDown);
    Envelope e{};
    // by default held; the slowest fall, as the chip takes one step of it even from full to full
    int level = 15, fall = 15, sustain = 31 << 8 | 3 << 6;
    if (g.decay > 0 && g.sustain < 0.06)
    {
        const auto [shift, step] = fine(decay, 8); // all the way down, by the finer of the two decays
        sustain = 3 << 14 | shift << 8 | step << 6;
        e.decay = decay;
    }
    else if (g.decay > 0 && g.sustain < 0.97)
        level = std::clamp(int(std::lround(g.sustain * 16)) - 1, 0, 15), fall = coarse(decay, 15);
    const auto [shift, step] = fine(std::max(g.attack, 0.001), 7);
    e.a1 = uint16_t(shift << 10 | step << 8 | fall << 4 | level);
    e.a2 = uint16_t(sustain | 1 << 5 | coarse(std::max(g.release, 0.02) / kDown, 31));
    return e;
}

// ---- writing

// The game's pan (0 left .. 127 right) with MIDI's balance, and the gain that keeps MIDI's power
struct Pan
{
    int to;
    double gain;
};
Pan ToPan(int p)
{
    static const std::array<Pan, 128> table = [] {
        const auto side = [](int i) { return (i < 64 ? 127 : i == 64 ? 120 : i < 80 ? 175 - i : std::max(0, 254 - 2 * i)) / 127.0; };
        std::array<Pan, 128> t{};
        for (int i = 0; i < 128; i++)
        {
            const double angle = (std::max(i, 1) - 1) / 126.0 * kPi / 2;
            double best = 1e30;
            for (int q = 0; q < 128; q++)
            {
                const double l = side(q), r = q ? side(128 - q) : 0, off = std::abs(std::atan2(r, l) - angle);
                if (off < best)
                    best = off, t[i] = { q, 1 / std::hypot(l, r) };
            }
        }
        t[64].to = 64;
        const double centre = t[64].gain;
        for (Pan& x : t)
            x.gain /= centre;
        return t;
    }();
    return table[std::clamp(p, 0, 127)];
}

int RegionPan(const Region& g)
{
    return 64 + int(std::lround(g.pan * 126));
}

double Square(int v)
{
    return (v / 127.0) * (v / 127.0);
}

void Put(Bytes& d, size_t at, uint32_t v, int n = 4)
{
    for (int i = 0; i < n; i++)
        d[at + i] = uint8_t(v >> 8 * i);
}

// What Loudness needs of each program's regions
struct Measure
{
    double power = 0, decay = 0;
};
using Measures = std::vector<std::vector<Measure>>;

Bytes MakeBank(Song& s, const Set& set, Measures& measures)
{
    constexpr size_t kTables = 0x20, kMaxHeader = 0x2800;
    Bytes samples(16, 0); // a silent block first
    std::map<std::tuple<int, bool, uint32_t, uint32_t, int>, Sample> have;
    std::vector<std::map<int, std::pair<int, int>>> used(s.programs.size()); // region -> lowest and highest key
    for (const Note& n : s.notes)
    {
        auto& keys = used[n.program].try_emplace(n.region, n.key, n.key).first->second;
        keys = { std::min(keys.first, n.key), std::max(keys.second, n.key) };
    }

    Bytes table;
    const auto add = [&](int v, int n = 1) {
        for (; n--; v >>= 8)
            table.push_back(uint8_t(v));
    };
    add(int(s.programs.size()) - 1, 2);
    table.resize((2 + 2 * s.programs.size() + 15) / 16 * 16);
    measures.assign(s.programs.size(), {});
    for (size_t p = 0; p < s.programs.size(); p++)
    {
        Program& prog = s.programs[p];
        const std::vector<Region>& regions = prog.instrument->regions;
        measures[p].resize(regions.size());
        if (used[p].empty() || table.size() > kMaxHeader)
        {
            Put(table, 2 + 2 * p, 0xFFFF, 2);
            continue;
        }
        std::map<int, Sample> tones;
        prog.scale = 1e-9;
        const auto level = [&](int r) { return regions[r].gain * tones[r].peak * ToPan(RegionPan(regions[r])).gain; };
        for (const auto& [r, keys] : used[p])
        {
            if (tones.size() == 128)
                break;
            const Region& g = regions[r];
            const auto [it, fresh] = have.try_emplace({ g.wave, g.loops, g.loopStart, g.loopLength, g.fine });
            if (fresh)
                it->second = AddSample(set.waves[g.wave], g, samples);
            tones[r] = it->second;
            prog.scale = std::max(prog.scale, level(r));
        }
        Put(table, 2 + 2 * p, uint32_t(table.size()), 2);
        // every tone whose keys hold the note sounds (here one); full level, centre
        add(0x80 | int(tones.size() - 1)), add(127), add(64), add(0), add(prog.bend), add(0x7F), add(0, 2);
        for (const auto& [r, sample] : tones)
        {
            const Region& g = regions[r];
            const Envelope e = MakeEnvelope(g, (used[p][r].first + used[p][r].second) / 2);
            // in 1/16 semitones: the key that plays the sample at 44100 Hz
            const int pitch = int(std::lround(16 * g.unity - 192 * std::log2(sample.rate / 44100) - 16 * g.fine / 100.0));
            const int centre = std::clamp((pitch + 8) >> 4, 0, 127), unit = int(sample.at / 16);
            const double volume = level(r) / prog.scale;
            add(g.lo), add(g.hi), add(centre), add(std::clamp(centre * 16 - pitch, -128, 127)), add(0x80), add(unit >> 16), add(unit, 2);
            add(e.a1, 2), add(e.a2, 2), add(int(std::lround(127 * volume))), add(ToPan(RegionPan(g)).to), add(prog.bend), add(0x7F);
            measures[p][r] = { sample.power * volume * volume, e.decay };
        }
    }
    samples.resize((samples.size() + 63) / 64 * 64);

    const size_t velocity = (0x80 + table.size() + 15) / 16 * 16 + 14, header = (kTables + velocity + 130 + 63) / 64 * 64;
    if (header > kMaxHeader)
        throw Bad("it uses too many instruments");
    Bytes d(header + samples.size());
    memcpy(&d[0], "INST", 4);
    Put(d, 0x08, uint32_t(header)), Put(d, 0x10, uint32_t(samples.size())), Put(d, 0x14, uint32_t(header));
    Put(d, 0x20, uint32_t(header - 0x30)), Put(d, 0x24, uint32_t(samples.size()));
    memcpy(&d[0x2C], "SShd", 4);
    Put(d, 0x30, 0x80), Put(d, 0x34, uint32_t(velocity));
    for (int i = 2; i < 27; i++)
        Put(d, 0x30 + 4 * i, 0xFFFFFFFF); // no other tables; the 28th, 0: samples counted in 16 bytes
    std::copy(table.begin(), table.end(), d.begin() + kTables + 0x80);
    for (int i = 0; i < 128; i++)
        d[kTables + velocity + 2 + i] = uint8_t(i); // velocity as it is
    std::copy(samples.begin(), samples.end(), d.begin() + ptrdiff_t(header));
    return d;
}

struct Levels // what a channel is set to
{
    int volume = 100, expression = 127, pan = 64, bend = 64, program = 0;
    double top = 0; // its loudest velocity, squared: velocities are written as if that were full
    bool Apply(const Change& c)
    {
        int& v = c.what == 'v' ? volume : c.what == 'x' ? expression : c.what == 'p' ? pan : c.what == 'b' ? bend : program;
        const bool changed = v != c.value;
        v = c.value;
        return changed;
    }
};

// How loud the song is at gain 1: the root mean square of its louder half
double Loudness(const Song& s, const Measures& measures)
{
    std::array<Levels, 16> ch;
    std::vector<double> seconds(size_t((s.end - s.start) / kTicks) + 2);
    size_t c = 0;
    for (const Note& n : s.notes)
    {
        for (; c < s.changes.size() && s.changes[c].time <= n.start; c++)
            ch[s.changes[c].channel].Apply(s.changes[c]);
        const Levels& l = ch[n.channel];
        const Measure& m = measures[n.program][n.region];
        const double a = Square(l.volume) * Square(l.expression) * Square(n.velocity) * s.programs[n.program].scale;
        double left = (n.end - n.start) / kTicks, at = (n.start - s.start) / kTicks;
        if (m.decay > 0)
            left = m.decay / 2 * (1 - std::exp(-2 * left / m.decay));
        while (left > 1e-6)
        {
            const double part = std::min(left, std::floor(at) + 1 - at);
            seconds[std::min(size_t(at), seconds.size() - 1)] += a * a * m.power * part;
            at += std::max(part, 1e-9), left -= part;
        }
    }
    std::sort(seconds.rbegin(), seconds.rend());
    seconds.resize((seconds.size() + 1) / 2);
    double sum = 0;
    for (const double v : seconds)
        sum += v;
    return std::sqrt(sum / double(seconds.size()));
}

Bytes MakeSequence(const Song& s, double gain)
{
    struct Out
    {
        int time, order;
        uint8_t size, data[6];
    };
    std::vector<Out> out;
    const auto set = [](Out& o, std::initializer_list<int> b) {
        o.size = uint8_t(b.size());
        std::transform(b.begin(), b.end(), o.data, [](int v) { return uint8_t(v); });
    };
    const auto add = [&](int time, int order, std::initializer_list<int> b) {
        out.push_back({ time, order, 0, {} });
        set(out.back(), b);
    };

    std::array<Levels, 16> ch;
    for (const Note& n : s.notes)
        ch[n.channel].top = std::max(ch[n.channel].top, Square(n.velocity));
    const auto plays = [&](int c) { return ch[c].top > 0; };
    const auto clamp7 = [](double v) { return std::clamp(int(std::lround(v)), 0, 127); };
    const auto volume = [&](int c) {
        const Levels& l = ch[c];
        return clamp7(127 * gain * Square(l.volume) * l.top * s.programs[l.program].scale * ToPan(l.pan).gain);
    };
    const auto state = [&](int time, int order, int c) {
        const Levels& l = ch[c];
        add(time, order, { 0xC0 | c, l.program });
        add(time, order, { 0xB0 | c, 7, volume(c) });
        add(time, order, { 0xB0 | c, 10, ToPan(l.pan).to });
        add(time, order, { 0xB0 | c, 11, clamp7(127 * Square(l.expression)) });
        add(time, order, { 0xB0 | c, 1, 0 });
        add(time, order, { 0xE0 | c, l.bend });
    };

    const int origin = s.start - kLead, us = int(480 / kTicks * 1e6);
    add(origin, 0, { 0xFF, 0x51, 3, us >> 16 & 255, us >> 8 & 255, us & 255 });
    // as the song starts: what is set up before its first note, and each channel's first instrument
    for (auto c = s.changes.rbegin(); c != s.changes.rend(); ++c)
        if (c->what == 'i')
            ch[c->channel].Apply(*c);
    size_t at = 0;
    for (; at < s.changes.size() && s.changes[at].time <= s.start; at++)
        ch[s.changes[at].channel].Apply(s.changes[at]);
    for (int c = 0; c < 16; c++)
        if (plays(c))
            state(origin + 1 + c * 8, 1, c);

    bool marked = false;
    const auto mark = [&] { // the loop comes back to here, with the channels as they are at its end
        add(s.loopStart, 2, { 0xB0, 99, 20 });
        for (int c = 0; c < 16; c++)
            if (plays(c))
                state(s.loopStart, 3, c);
        marked = true;
    };
    std::map<std::pair<int, char>, size_t> recent;
    for (; at < s.changes.size() && s.changes[at].time < s.end; at++)
    {
        const Change& c = s.changes[at];
        const int n = c.channel;
        if (!marked && c.time > s.loopStart)
            mark();
        if (!ch[n].Apply(c) || !plays(n))
            continue;
        // the sequencer steps 60 times a second: changes closer than that are one
        const auto put = [&](char what, std::initializer_list<int> b) {
            const auto r = recent.find({ n, what });
            if (r != recent.end() && c.time - out[r->second].time < 16 && (out[r->second].time > s.loopStart) == marked)
                return set(out[r->second], b);
            recent[{ n, what }] = out.size();
            add(c.time, 4, b);
        };
        switch (c.what)
        {
        case 'i':
            add(c.time, 4, { 0xC0 | n, c.value });
            recent.erase({ n, 'v' });
            put('v', { 0xB0 | n, 7, volume(n) });
            break;
        case 'p':
            put('p', { 0xB0 | n, 10, ToPan(c.value).to });
            put('v', { 0xB0 | n, 7, volume(n) });
            break;
        case 'v': put('v', { 0xB0 | n, 7, volume(n) }); break;
        case 'x': put('x', { 0xB0 | n, 11, clamp7(127 * Square(c.value)) }); break;
        case 'b': put('b', { 0xE0 | n, c.value }); break;
        }
    }
    if (!marked)
        mark();
    for (const Note& n : s.notes)
    {
        add(n.start, 6, { 0x90 | n.channel, n.key, std::max(1, clamp7(127 * Square(n.velocity) / ch[n.channel].top)) });
        add(n.end, 1, { 0x90 | n.channel, n.key, 0 });
    }
    add(s.end, 8, { 0xB0, 99, 30 });
    add(s.end + 480, 9, { 0xFF, 0x2F, 0 });
    std::stable_sort(out.begin(), out.end(), [](const Out& a, const Out& b) { return a.time != b.time ? a.time < b.time : a.order < b.order; });

    Bytes d{ 'S', 's', 'q', 't', 0, 0, 0, 0, 12, 0, 0, 0, 'S', 's', 's', 'q', 480 & 255, 480 >> 8, 0, 0, 0 };
    int status = -1;
    for (size_t i = 0; i < out.size(); i++)
    {
        const Out& o = out[i];
        const int skip = o.data[0] == status && status != 0xFF;
        d.insert(d.end(), o.data + skip, o.data + o.size);
        status = o.order == 2 ? -1 : o.data[0]; // coming back to the loop's start, the event before was its end
        if (i + 1 == out.size())
            break;
        const uint32_t gap = uint32_t(out[i + 1].time - o.time);
        for (int shift = 28; shift; shift -= 7)
            if (gap >> shift)
                d.push_back(uint8_t((gap >> shift & 127) | 128));
        d.push_back(uint8_t(gap & 127));
    }
    return d;
}
}

bool hal::MakeMidiSong(const Bytes& midi, const Bytes& dls, size_t maxSqt, GameSong& out, std::string& note)
{
    note.clear();
    try
    {
        const Set set = ReadSet(dls);
        Song s = Arrange(ReadMidi(midi), set);
        for (int tries = 0;; tries++)
        {
            Fit(s, set);
            if (s.notes.empty())
                throw Bad("it has no notes to play");
            Measures measures;
            out.ins = MakeBank(s, set, measures);
            const double loud = Loudness(s, measures);
            out.sqt = MakeSequence(s, loud > 0 ? kLoudness / loud : 1);
            if (out.sqt.size() <= maxSqt)
                return true;
            if (tries == 4)
                throw Bad("it has too many notes");
            // more than the game has room for: as much of it as fits
            s.end = s.start + int((s.end - s.start) * 0.95 * double(maxSqt) / double(out.sqt.size()));
            if (s.loopStart >= s.end - int(2 * kTicks))
                s.loopStart = s.start;
            note = "it is too long, so it starts over after " + std::to_string(int((s.end - s.start) / kTicks)) + " seconds";
        }
    }
    catch (const std::exception& e)
    {
        note = e.what();
        return false;
    }
}
