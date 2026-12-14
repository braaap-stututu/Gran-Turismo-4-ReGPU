// A MIDI file as one of the game's menu songs (src/hal/music_pack.cpp plays it).
//
// The notes become a .sqt sequence, which is close to MIDI itself: the same note, controller and
// program events on 16 channels, with loop marks. The instruments are GT4's own, out of the .ins banks
// of its menu music. Those are in no General MIDI order, so a table made by measuring them all
// (midi_match.h) says how near each comes to each General MIDI instrument, key by key. Each of the
// song's instruments gets the nearest over the notes it plays; two that would share one are kept apart
// where there is another nearly as good. The samples and envelopes go into the new bank as they are.
//
// What differs, and is worked out here:
// - MIDI squares volume, expression and velocity; GT4 multiplies them as they are.
// - the sequencer has no sustain pedal: the notes are written longer instead.
// - the instruments are brought to the levels General MIDI's have, so that the parts stay in balance.
// - the sound chip plays a sample at up to four times its speed, two octaves above GT4's recording or
//   a little more. Notes above that get a copy at half the rate, good for another octave.
// - songs are brought to about the loudness of the game's own.
#include "hal/midi_song.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <list>
#include <map>
#include <stdexcept>
#include <string_view>

#include "hal/midi_match.h"

namespace
{
using Bytes = std::vector<uint8_t>;

constexpr double kTicks = 960;      // .sqt ticks a second: 480 a beat at 120 bpm, whatever the MIDI's tempo
constexpr int kLead = 160;          // ticks for the channels to be set up before the first note
constexpr int kVoices = 38;         // of the game's 46; the rest are for menu sounds and ringing notes
constexpr double kLoudness = 0.275; // the level songs are brought to, as Loudness() measures it
constexpr size_t kRoom = 0x117000;  // bytes of samples a bank has room for, less a little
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

// ---- the game's instruments

struct Region // a tone: a sample on a range of keys
{
    int lo = 0, hi = 127, group = 0, wave = -1;
    int pitch = 960;  // the key that plays the sample at 44100 Hz, in 1/16 semitones
    double gain = 1;  // amplitude
    uint16_t a1 = 0, a2 = 0; // the envelope: the sound chip's two registers
    uint8_t pan = 64, flags = 0x80; // flags, the bank's: 0x80 to the reverb, 1 looped
};
struct Instrument
{
    uint32_t bank = 0, program = 0; // bank bit 31: a drum kit
    std::vector<Region> regions;    // all that hold a key sound: a pair for stereo
};
struct Wave // PS2 ADPCM, 28 samples to 16 bytes
{
    std::string_view data;
    bool loops = false;
    std::vector<int16_t> pcm; // decoded when it is first asked for, by Decode
    size_t loopStart = 0;
};
struct Set
{
    std::vector<Instrument> instruments;
    std::vector<Wave> waves;
    std::list<Bytes> made; // the data of those that are not the disc's
};

uint32_t U(const Bytes& d, size_t at, int n)
{
    if (at + size_t(n) > d.size())
        throw Bad("the disc's instruments are cut short");
    uint32_t v = 0;
    while (n--)
        v = v << 8 | d[at + size_t(n)];
    return v;
}

void Decode(Wave& w)
{
    if (!w.pcm.empty())
        return;
    static constexpr int kFilter[5][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
    int h1 = 0, h2 = 0;
    for (size_t b = 0; b < w.data.size(); b += 16)
    {
        const uint8_t* d = reinterpret_cast<const uint8_t*>(w.data.data() + b);
        const int shift = d[0] & 15, f = std::min(d[0] >> 4, 4);
        if (d[1] & 4)
            w.loopStart = w.pcm.size();
        for (int i = 0; i < 28; i++)
        {
            const int q = int16_t(uint16_t((d[2 + i / 2] >> (i & 1) * 4 & 15) << 12)) >> shift;
            const int y = std::clamp(q + ((h1 * kFilter[f][0] + h2 * kFilter[f][1] + 32) >> 6), -32768, 32767);
            w.pcm.push_back(int16_t(y));
            h2 = h1, h1 = y;
        }
    }
}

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

// A copy of the sample at half the rate, so that it can be played an octave higher
Wave Half(Wave& w, std::list<Bytes>& made)
{
    Decode(w);
    const int64_t size = int64_t(w.pcm.size()), from = w.loops ? int64_t(w.loopStart) : 0, turn = size - from;
    const auto pcm = [&](int64_t i) -> double {
        if (i < 0 || (i >= size && !w.loops))
            return 0;
        return w.pcm[size_t(i < size ? i : from + (i - from) % turn)];
    };
    // a loop is whole blocks: one that is an odd number of them goes round twice
    const size_t start = size_t(from + 55) / 56, blocks = w.loops ? start + size_t(turn % 56 ? turn / 28 : turn / 56) : size_t(size + 55) / 56;
    std::vector<double> x(blocks * 28);
    for (size_t i = 0; i < x.size(); i++)
    {
        double sum = 0, weight = 0;
        for (int k = -24; k <= 24; k++) // a low pass just under the new half rate
        {
            const double a = kPi * k * 0.46, c = (k ? std::sin(a) / a : 1) * (0.5 + 0.5 * std::cos(kPi * k / 25));
            sum += c * pcm(int64_t(i) * 2 + k), weight += c;
        }
        x[i] = std::clamp(sum / weight, -32768.0, 32767.0);
    }
    Bytes& d = made.emplace_back();
    Encode(x, start, w.loops, d);
    return { std::string_view(reinterpret_cast<const char*>(d.data()), d.size()), w.loops };
}

// What the sound driver's pan makes of one side: i for the left, 128 - i for the right
double Side(int i)
{
    return (i < 64 ? 127 : i == 64 ? 120 : i < 80 ? 175 - i : std::max(0, 254 - 2 * i)) / 127.0;
}

// What the song plays, by instrument
struct Played
{
    std::array<int, 128> keys{}; // how often each
    double bend = 0;             // the most its notes are bent up, in semitones
};
using Use = std::map<uint32_t, Played>; // General MIDI program, with bit 31 a drum kit

// One of a match's measures, averaged over the notes a part plays
template <class T>
double Over(const std::array<int, 128>& keys, const T (&measure)[6])
{
    double sum = 0, n = 0;
    for (int key = 0; key < 128; key++)
        if (const int count = keys[size_t(key)])
        {
            const double at = std::clamp((key - 36) / 12.0, 0.0, 5.0);
            const int i = std::min(int(at), 4);
            sum += count * (measure[i] + (measure[i + 1] - measure[i]) * (at - i)), n += count;
        }
    return n ? sum / n : 0;
}

struct Reading // sets the bank's waves apart while instruments are read
{
    Set& set;
    const hal::GameBanks& banks;
    std::map<std::string_view, int> have;
    std::map<int, int> halves; // wave -> its copy at half the rate

    int Sample(const Bytes& d, size_t at)
    {
        size_t end = at;
        uint32_t flags;
        do
            flags = U(d, end, 2) >> 8, end += 16;
        while (!(flags & 1) && end + 16 <= d.size());
        const std::string_view data(reinterpret_cast<const char*>(&d[at]), end - at);
        const auto [i, fresh] = have.try_emplace(data, int(set.waves.size()));
        if (fresh)
            set.waves.push_back({ data, (flags & 2) != 0 });
        return i->second;
    }

    // a program's tones; layers: every one that holds a key sounds, not just the first
    std::vector<Region> Program(int bank, int program, bool* layers = nullptr)
    {
        const Bytes& d = banks[size_t(bank)];
        if (d.size() < 0xA0 || memcmp(d.data(), "INST", 4))
            throw Bad("the game's instruments could not be read from the disc");
        const size_t samples = U(d, 0x14, 4), size = U(d, 0x10, 4), table = 0x20 + U(d, 0x30, 4);
        const uint32_t unit = U(d, 0x30 + 4 * 27, 4) ? 8 : 16, at = U(d, table + 2 + 2 * size_t(program), 2);
        if (at == 0xFFFF)
            throw Bad("the game's instruments are not the ones expected");
        const size_t head = table + at;
        const int kind = int(U(d, head, 1)), first = int(U(d, head + 6, 1)), last = int(U(d, head + 7, 1));
        const double level = U(d, head + 1, 1) / 127.0;
        if (layers)
            *layers = kind != 0xFF && kind & 0x80;
        std::vector<Region> all;
        for (int i = 0; i < (kind == 0xFF ? last - first + 1 : (kind & 127) + 1); i++)
        {
            const size_t t = head + 8 + 16 * size_t(i);
            Region g;
            g.lo = int(U(d, t, 1)), g.hi = int(U(d, t + 1, 1));
            if (kind == 0xFF) // one tone a key
                g.lo = g.hi = first + i;
            g.pitch = 16 * int(U(d, t + 2, 1)) - int8_t(U(d, t + 3, 1));
            g.flags = uint8_t(U(d, t + 4, 1)) & 0x81;
            const size_t offset = size_t(U(d, t + 5, 1) << 16 | U(d, t + 6, 2)) * unit;
            g.a1 = uint16_t(U(d, t + 8, 2)), g.a2 = uint16_t(U(d, t + 10, 2));
            g.gain = level * U(d, t + 12, 1) / 127.0, g.pan = uint8_t(U(d, t + 13, 1));
            g.wave = offset < size ? Sample(d, samples + offset) : -1;
            all.push_back(g);
        }
        return all;
    }

    Instrument Melodic(int program, const midi_match::Match& m, double gain)
    {
        const midi_match::Sound& sound = midi_match::kSounds[m.sound];
        Instrument out{ 0, uint32_t(program), {} };
        bool layers = false;
        const std::vector<Region> all = Program(sound.bank, sound.program, &layers);
        int lo = 127, hi = 0;
        for (const Region& g : all)
            if (g.wave >= 0)
                lo = std::min(lo, g.lo), hi = std::max(hi, g.hi);
        for (size_t i = 0; i < all.size(); i++)
        {
            Region g = all[i];
            if (g.wave < 0)
                continue;
            g.gain *= gain;
            g.lo = g.lo == lo ? 0 : g.lo, g.hi = g.hi == hi ? 127 : g.hi; // the ends go all the way
            // without layers the first tone that holds a key is the one that sounds
            const auto hidden = [&](int key) {
                return !layers && std::any_of(all.begin(), all.begin() + ptrdiff_t(i), [&](const Region& o) { return o.wave >= 0 && o.lo <= key && key <= o.hi; });
            };
            while (g.lo <= g.hi && hidden(g.lo))
                g.lo++;
            while (g.lo <= g.hi && hidden(g.hi))
                g.hi--;
            if (g.lo <= g.hi)
                out.regions.push_back(g);
        }
        return out;
    }

    // Notes above what the sound chip can do get samples of a lower rate
    void Reach(Instrument& instrument, const Played& played)
    {
        for (size_t i = 0; i < instrument.regions.size(); i++) // those it adds too
        {
            Region g = instrument.regions[i];
            constexpr double kMost = 192 * 2.12; // log2 of 4 * 48000 / 44100
            const int top = int(std::floor((g.pitch + kMost) / 16 - played.bend));
            if (top >= g.hi || std::none_of(played.keys.begin() + std::max(g.lo, top + 1), played.keys.begin() + g.hi + 1, [](int n) { return n > 0; }))
                continue;
            const auto [half, fresh] = halves.try_emplace(g.wave, int(set.waves.size()));
            if (fresh)
            {
                if (set.waves[size_t(g.wave)].data.size() < 64)
                {
                    halves.erase(half);
                    continue;
                }
                Wave w = Half(set.waves[size_t(g.wave)], set.made);
                set.waves.push_back(std::move(w));
            }
            g.wave = half->second, g.pitch += 192;
            if (top < g.lo)
                instrument.regions[i--] = g;
            else
            {
                instrument.regions[i].hi = top, g.lo = top + 1;
                instrument.regions.push_back(g);
            }
        }
    }

    Instrument Kit(int kit)
    {
        Instrument out{ 1u << 31, uint32_t(midi_match::kKits[kit]), {} };
        std::map<std::pair<int, int>, std::vector<Region>> programs;
        for (int key = midi_match::kFirstDrum; key <= midi_match::kLastDrum; key++)
        {
            const midi_match::Drum& m = midi_match::kDrums[kit][key - midi_match::kFirstDrum];
            if (m.tone == 255)
                continue;
            const auto [p, fresh] = programs.try_emplace({ m.bank, m.program });
            if (fresh)
                p->second = Program(m.bank, m.program);
            if (m.tone >= p->second.size() || p->second[m.tone].wave < 0)
                throw Bad("the game's drums are not the ones expected");
            Region g = p->second[m.tone];
            g.gain = std::pow(10, m.gain / 40.0) / std::hypot(Side(g.pan), Side(128 - g.pan)); // measured as one voice
            g.lo = g.hi = key, g.pitch = 16 * key - m.pitch;
            g.group = key == 42 || key == 44 || key == 46; // the hi-hat
            out.regions.push_back(g);
        }
        return out;
    }
};

const Instrument* Find(const Set& set, bool drums, uint32_t program)
{
    // the one asked for; for drums the kit's family, the plain kit
    for (const uint32_t p : { program, drums ? program & ~7u : program, 0u })
        for (const Instrument& i : set.instruments)
            if (i.bank == (drums ? 1u << 31 : 0) && i.program == p)
                return &i;
    return nullptr;
}

// The game's instruments for the song's parts: near in sound, unlike each other, and not more than fit
Set Choose(const Use& use, const hal::GameBanks& banks, size_t room)
{
    Set set;
    Reading reading{ set, banks, {} };
    for (int kit = 0; kit < 8; kit++)
        set.instruments.push_back(reading.Kit(kit));

    struct Part
    {
        int program;
        double weight = 0;
        std::array<double, 8> unlike{};
        std::array<Instrument, 8> instruments;
        std::array<std::vector<int>, 8> waves; // that its notes need
        int choice = 0;
    };
    std::vector<Part> parts;
    std::vector<int> drums; // the drums' waves: they are in whatever they take
    double notes = 0;
    for (const auto& [program, played] : use)
    {
        const std::array<int, 128>& keys = played.keys;
        if (program >> 31)
        {
            for (const Region& g : Find(set, true, program & 127)->regions)
                if (keys[size_t(g.lo)])
                    drums.push_back(g.wave);
            continue;
        }
        Part p;
        p.program = int(program);
        for (const int n : keys)
            p.weight += n;
        for (int i = 0; i < 8; i++)
        {
            const midi_match::Match& m = midi_match::kMatch[program][i];
            p.unlike[size_t(i)] = Over(keys, m.off) / 8;
            p.instruments[size_t(i)] = reading.Melodic(int(program), m, std::pow(10, Over(keys, m.gain) / 40));
            reading.Reach(p.instruments[size_t(i)], played);
            for (const Region& g : p.instruments[size_t(i)].regions)
                if (std::any_of(keys.begin() + g.lo, keys.begin() + g.hi + 1, [](int n) { return n > 0; }))
                    p.waves[size_t(i)].push_back(g.wave);
        }
        notes += p.weight;
        parts.push_back(std::move(p));
    }
    const auto family = [](const Part& p, int i) { return midi_match::kSounds[midi_match::kMatch[p.program][i].sound].family; };
    for (double perByte = 0;; perByte = perByte ? perByte * 2 : 1e-6)
    {
        for (int turn = 0; turn < 8; turn++)
            for (Part& p : parts)
            {
                double least = 1e30;
                for (int i = 0; i < 8; i++)
                {
                    double cost = p.unlike[size_t(i)] * p.weight / notes;
                    for (const Part& o : parts)
                        if (&o != &p && family(o, o.choice) == family(p, i))
                            cost += std::min(o.weight, p.weight) / notes;
                    for (const int w : p.waves[size_t(i)])
                        cost += perByte * double(set.waves[size_t(w)].data.size());
                    if (cost < least)
                        least = cost, p.choice = i;
                }
            }
        std::vector<int> waves = drums;
        for (const Part& p : parts)
            waves.insert(waves.end(), p.waves[size_t(p.choice)].begin(), p.waves[size_t(p.choice)].end());
        std::sort(waves.begin(), waves.end());
        waves.erase(std::unique(waves.begin(), waves.end()), waves.end());
        size_t size = 0;
        for (const int w : waves)
            size += set.waves[size_t(w)].data.size();
        if (size <= room || perByte > 1)
            break;
    }
    for (Part& p : parts)
        set.instruments.push_back(std::move(p.instruments[size_t(p.choice)]));
    return set;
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

// Channel 10 is the drums; so is one with bank 127, a drum kit in Yamaha's XG
bool Drums(int channel, int bank)
{
    return channel == 9 || bank == 127;
}

Use Instruments(const Midi& m)
{
    std::array<double, 16> bent{}, range;
    std::array<int, 16> bank{}, program{}, rpn;
    range.fill(2), rpn.fill(0x3FFF);
    for (const Event& e : m.events)
    {
        const size_t c = e.channel;
        if (e.kind == Kind::Bend)
            bent[c] = std::max(bent[c], range[c] * ((e.b << 7 | e.a) - 8192) / 8192);
        else if (e.kind == Kind::Control && e.a == 6 && rpn[c] == 0)
            range[c] = std::clamp(int(e.b), 1, 24);
        else if (e.kind == Kind::Control && (e.a == 98 || e.a == 99))
            rpn[c] = 0x3FFF;
        else if (e.kind == Kind::Control && e.a == 100)
            rpn[c] = (rpn[c] & 0x3F80) | e.b;
        else if (e.kind == Kind::Control && e.a == 101)
            rpn[c] = (rpn[c] & 127) | e.b << 7;
    }
    Use use;
    for (const Event& e : m.events)
        if (e.kind == Kind::Program)
            program[e.channel] = e.a;
        else if (e.kind == Kind::Control && e.a == 0)
            bank[e.channel] = e.b;
        else if (e.kind == Kind::NoteOn)
        {
            Played& p = use[uint32_t(program[e.channel]) | (Drums(e.channel, bank[e.channel]) ? 1u << 31 : 0)];
            p.keys[e.a]++;
            p.bend = std::max(p.bend, bent[e.channel]);
        }
    return use;
}

Song Arrange(const Midi& m, const Set& set)
{
    Song s;
    struct Channel
    {
        int msb = 0, program = 0, rpn = 0x3FFF, range = 2, current = -1;
        bool pedal = false;
        std::array<int, 128> on; // the key's sounding note
        std::vector<int> held;   // let go, but the pedal holds them
    };
    std::array<Channel, 16> channels;
    for (Channel& c : channels)
        c.on.fill(-1);
    const auto program = [&](int ch) {
        const Channel& c = channels[ch];
        const Instrument* i = Find(set, Drums(ch, c.msb), uint32_t(c.program));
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
                if (i.bank >> 31 && !set.waves[size_t(i.regions[s.notes[n].region].wave)].loops)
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

// How many voices a note takes
int Voices(const Song& s, const Note& n)
{
    const std::vector<Region>& r = s.programs[n.program].instrument->regions;
    return int(std::count_if(r.begin(), r.end(), [&](const Region& g) { return g.lo <= n.key && n.key <= g.hi; }));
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
        const Wave& w = set.waves[size_t(g.wave)];
        int64_t end = std::min(n.end, s.end - 1);
        if (!w.loops)
            end = std::min<int64_t>(end, n.start + 2 + int64_t(double(w.data.size() / 16 * 28) * std::exp2((g.pitch - 16 * n.key) / 192.0) / 44100 * kTicks));
        n.end = int(std::max<int64_t>(end, n.start + 1));
        // a little longer than held, for the release
        std::erase_if(sounding, [&](int o) { return s.notes[o].end + int(kTicks / 10) <= n.start; });
        int voices = Voices(s, n);
        for (const int o : sounding)
            voices += Voices(s, s.notes[o]);
        while (voices > kVoices && !sounding.empty())
        {
            const auto oldest = std::min_element(sounding.begin(), sounding.end(), [&](int a, int b) { return s.notes[a].start < s.notes[b].start; });
            s.notes[*oldest].end = std::max(s.notes[*oldest].start + 1, std::min(s.notes[*oldest].end, n.start));
            voices -= Voices(s, s.notes[*oldest]);
            sounding.erase(oldest);
        }
        sounding.push_back(int(i));
    }
}

// ---- levels

// The sound chip's envelope of a held note, a sample at a time
struct Envelope
{
    int a1, a2, phase = 0, level = 0, wait = 0;

    double Next()
    {
        if (--wait > 0)
            return level / 32768.0;
        const bool attack = phase == 0, decay = phase == 1, falls = decay || (phase == 2 && a2 & 0x4000);
        const bool curved = decay || (attack ? a1 : a2) & 0x8000;
        const int shift = attack ? a1 >> 10 & 31 : decay ? a1 >> 4 & 15 : a2 >> 8 & 31;
        const int rate = attack ? a1 >> 8 & 3 : decay ? 0 : a2 >> 6 & 3;
        wait = 1 << std::max(0, shift - 11);
        int step = (falls ? rate - 8 : 7 - rate) * (1 << std::max(0, 11 - shift));
        if (curved && !falls && level > 0x6000)
            wait *= 4;
        if (curved && falls)
            step = step * level >> 15;
        level = std::clamp(level + step, 0, 32767);
        if (attack && level == 32767)
            phase = 1;
        else if (decay && level <= ((a1 & 15) + 1) * 0x800)
            phase = 2;
        return level / 32768.0;
    }
};

// What a held note gives out: the energy of each fiftieth of a second, at full volume.
// Bass counts for less, as it does to the ear.
constexpr double kStep = 0.02;
using Curve = std::vector<double>;

void AddCurve(Curve& curve, const Region& g, Wave& w, int key)
{
    Decode(w);
    const double pace = 44100 / 48000.0 * std::exp2((16 * key - g.pitch) / 192.0), pole = std::exp(-2 * kPi * 150 / 48000);
    const double left = Side(g.pan), right = Side(128 - g.pan), gain = g.gain * g.gain * (left * left + right * right);
    const size_t size = w.pcm.size();
    Envelope envelope{ g.a1, g.a2 };
    double at = 0, low = 0;
    for (double& step : curve)
    {
        double sum = 0;
        for (int i = 0; i < int(48000 * kStep); i++)
        {
            if (at >= double(size))
            {
                if (!w.loops)
                    return;
                at = double(w.loopStart) + std::fmod(at - double(size), double(size - w.loopStart));
            }
            const double v = w.pcm[size_t(at)] / 32768.0 * envelope.Next();
            low = low * pole + v * (1 - pole);
            sum += (v - low) * (v - low);
            at += pace;
        }
        step += sum / 48000 * gain;
    }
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
        std::array<Pan, 128> t{};
        for (int i = 0; i < 128; i++)
        {
            const double angle = (std::max(i, 1) - 1) / 126.0 * kPi / 2;
            double best = 1e30;
            for (int q = 0; q < 128; q++)
            {
                const double l = Side(q), r = q ? Side(128 - q) : 0, off = std::abs(std::atan2(r, l) - angle);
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

double Square(int v)
{
    return (v / 127.0) * (v / 127.0);
}

void Put(Bytes& d, size_t at, uint32_t v, int n = 4)
{
    for (int i = 0; i < n; i++)
        d[at + i] = uint8_t(v >> 8 * i);
}

Bytes MakeBank(Song& s, const Set& set)
{
    constexpr size_t kTables = 0x20, kMaxHeader = 0x2800;
    Bytes samples(16, 0); // a silent block first
    std::map<int, size_t> have; // wave -> where it is in the bank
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
    for (size_t p = 0; p < s.programs.size(); p++)
    {
        Program& prog = s.programs[p];
        const std::vector<Region>& regions = prog.instrument->regions;
        if (used[p].empty() || table.size() > kMaxHeader)
        {
            Put(table, 2 + 2 * p, 0xFFFF, 2);
            continue;
        }
        // the tones that share a used one's keys sound along with it
        const std::map<int, std::pair<int, int>> first = used[p];
        for (const auto& [r, keys] : first)
            for (int o = 0; o < int(regions.size()); o++)
                if (o != r && regions[o].lo <= keys.second && keys.first <= regions[o].hi)
                    used[p].try_emplace(o, keys);
        std::map<int, size_t> tones;
        prog.scale = 1e-9;
        for (const auto& [r, keys] : used[p])
        {
            if (tones.size() == 128)
                break;
            const std::string_view data = set.waves[size_t(regions[r].wave)].data;
            const auto [it, fresh] = have.try_emplace(regions[r].wave, samples.size());
            if (fresh)
                samples.insert(samples.end(), data.begin(), data.end());
            tones[r] = it->second;
            prog.scale = std::max(prog.scale, regions[r].gain);
        }
        Put(table, 2 + 2 * p, uint32_t(table.size()), 2);
        // every tone whose keys hold the note sounds; full level, centre
        add(0x80 | int(tones.size() - 1)), add(127), add(64), add(0), add(prog.bend), add(0x7F), add(0, 2);
        for (const auto& [r, at] : tones)
        {
            const Region& g = regions[r];
            const int centre = std::clamp((g.pitch + 8) >> 4, 0, 127), unit = int(at / 16);
            const double volume = g.gain / prog.scale;
            add(g.lo), add(g.hi), add(centre), add(std::clamp(centre * 16 - g.pitch, -128, 127)), add(g.flags), add(unit >> 16), add(unit, 2);
            add(g.a1, 2), add(g.a2, 2), add(std::clamp(int(std::lround(127 * volume)), 1, 127)), add(g.pan), add(prog.bend), add(0x7F);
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
double Loudness(const Song& s, Set& set)
{
    std::map<std::pair<int, int>, Curve> curves; // by program and key
    for (const Note& n : s.notes) // each long enough for its longest note, to 3 seconds
    {
        Curve& c = curves[{ n.program, n.key }];
        c.resize(std::max(c.size(), size_t(std::clamp((n.end - n.start) / kTicks, kStep, 3.0) / kStep + 0.999)));
    }
    for (auto& [at, curve] : curves)
        for (const Region& g : s.programs[size_t(at.first)].instrument->regions)
            if (g.lo <= at.second && at.second <= g.hi)
                AddCurve(curve, g, set.waves[size_t(g.wave)], at.second);

    std::array<Levels, 16> ch;
    std::vector<double> seconds(size_t((s.end - s.start) / kTicks) + 2);
    size_t c = 0;
    for (const Note& n : s.notes)
    {
        for (; c < s.changes.size() && s.changes[c].time <= n.start; c++)
            ch[s.changes[c].channel].Apply(s.changes[c]);
        const Levels& l = ch[n.channel];
        const double a = Square(l.volume) * Square(l.expression) * Square(n.velocity), at = (n.start - s.start) / kTicks;
        const Curve& curve = curves[{ n.program, n.key }];
        const size_t steps = size_t((n.end - n.start) / kTicks / kStep + 0.999);
        for (size_t i = 0; i < steps; i++)
            seconds[std::min(size_t(at + double(i) * kStep), seconds.size() - 1)] += a * a * curve[std::min(i, curve.size() - 1)];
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

const char* hal::GameBankPath(size_t i)
{
    static const auto paths = [] {
        std::array<std::string, std::tuple_size_v<GameBanks>> p;
        for (size_t n = 0; n < p.size(); n++)
            p[n] = std::string("music/us/") + midi_match::kBanks[n] + ".ins";
        return p;
    }();
    return paths[i].c_str();
}

bool hal::MakeMidiSong(const Bytes& midi, const GameBanks& banks, size_t maxSqt, GameSong& out, std::string& note)
{
    note.clear();
    try
    {
        const Midi m = ReadMidi(midi);
        Set set = Choose(Instruments(m), banks, kRoom);
        Song s = Arrange(m, set);
        for (int tries = 0;; tries++)
        {
            Fit(s, set);
            if (s.notes.empty())
                throw Bad("it has no notes to play");
            out.ins = MakeBank(s, set);
            const double loud = Loudness(s, set);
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
