// The BGM stream server, natively: pdistr.irx's 'PBGM' (0x5042474D).
//
// GT4's music is .ads files streamed off the disc: a 0x28-byte header ('SShd' size 0x18, codec,
// rate, channels, interleave, -1, -1, 'SSbd', body bytes), then the body, SPU2 ADPCM in 0x400-byte
// chunks per channel, left then right. pdistr plays it on core 1 voices 22/23 from a sound-RAM ring;
// here a thread decodes it ahead into a ring of source-rate frames and the SPU2 mix pulls it at 48 kHz
// (hal::spu2::SetMusic), so the music never takes the sound driver's voices.
//
// Functions (pdistr 0xD4C; all but 8 are fire and forget):
//   1 play { u32 sector, u32 bytes, u32 loop, u32 ring size, char path[] }: the stream starts at the
//     header; a looping one goes on from body start (offset 0x28) at its end
//   2 stop; 3 fade rate (x 32768, added to the fade level every 10 ms; at 0 the stream stops);
//   4 volume (x 32768); 5 fade level (x 32768, ends a fade); 6 pause; 7 resume; 9 mono downmix
//   8 status -> { s64 microseconds into this pass, s64 frames into this pass, u32 passes, u32 ended }:
//     the race's music cues (RaceBGMPS2) follow it, and a one-shot's end advances the playlist
//
// An mp3 from the Jukebox (src/hal/mp3_music.cpp) comes as a play of its stand-in file: the armed song plays
// instead, decoded into the same ring, so volume, fades, pause and the end of the song work as for the game's.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "hal/disc_volume.h"
#include "hal/iop.h"
#include "hal/mp3_music.h"
#include "hal/spu2.h"
#include "host/log.h"

namespace
{
constexpr uint32_t kHeader = 0x28;
constexpr uint32_t kRing = 1u << 16; // source frames decoded ahead (~1.5 s at 44.1 kHz)

struct Adpcm
{
    int32_t s1 = 0, s2 = 0;
};

void DecodeBlock(const uint8_t* b, Adpcm& h, int16_t* out)
{
    hal::spu2::DecodeAdpcmBlock(b, h.s1, h.s2, out);
}

struct Bgm
{
    std::mutex lock;
    std::condition_variable wake;
    // the stream (set by play, read by the decoder)
    uint32_t gen = 0;
    bool active = false, loop = false;
    uint64_t base = 0;
    uint32_t rate = 44100, channels = 2, interleave = 0x400, body = 0;
    uint64_t passFrames = 0;
    int mp3 = -1; // the song playing in place of the stand-in, -1 for the disc's own stream
    // decoder
    uint32_t readPos = 0; // body bytes decoded this pass
    Adpcm hist[2];
    bool eof = false;
    // ring of decoded stereo frames
    std::vector<int16_t> ring = std::vector<int16_t>(size_t(kRing) * 2);
    uint32_t rHead = 0, rCount = 0;
    // playback (the audio thread)
    bool valid = false, paused = false, ended = false, mono = false;
    uint64_t played = 0; // source frames played since the start
    uint32_t phase = 0; // 16.16 position between hist frames
    int32_t tap[4][2]{};
    int32_t volume = 0x8000, level = 0x8000, fadeRate = 0;
    uint32_t fadeTick = 0;
};
Bgm g;

constexpr uint32_t kMp3Chunk = 4096; // frames an mp3 decodes ahead per step

// An mp3 pass: opens the song for a new play, then decodes a chunk into the ring. The lock is held on entry and exit.
void Mp3Step(std::unique_lock<std::mutex>& lk, std::unique_ptr<hal::Mp3Stream>& song, uint32_t& songGen, std::vector<int16_t>& pcm)
{
    const uint32_t gen = g.gen;
    const int which = g.mp3;
    lk.unlock();
    if (songGen != gen)
        song = hal::Mp3Stream::Open(which), songGen = gen;
    uint32_t got = 0;
    pcm.resize(size_t(kMp3Chunk) * 2);
    if (song)
    {
        got = song->Read(pcm.data(), kMp3Chunk);
        if (got == 0 && g.loop && song->Rewind())
            got = song->Read(pcm.data(), kMp3Chunk);
    }
    lk.lock();
    if (gen != g.gen)
        return; // a new play (or a stop) while decoding
    if (!song)
    {
        g.eof = true;
        return;
    }
    g.rate = song->Rate();
    g.passFrames = song->Frames();
    for (uint32_t i = 0; i < got; i++)
    {
        const uint32_t w = (g.rHead + g.rCount) % kRing;
        g.ring[w * 2] = pcm[i * 2], g.ring[w * 2 + 1] = pcm[i * 2 + 1];
        g.rCount++;
    }
    if (got == 0)
        g.eof = true;
}

void Decoder()
{
    std::vector<uint8_t> raw;
    std::vector<int16_t> pcm;
    std::unique_ptr<hal::Mp3Stream> song;
    uint32_t songGen = ~0u;
    std::unique_lock lk(g.lock);
    for (;;)
    {
        g.wake.wait(lk, [] {
            return g.active && !g.eof && kRing - g.rCount >= (g.mp3 >= 0 ? kMp3Chunk : 8 * (g.interleave / 16) * 28);
        });
        if (g.mp3 >= 0)
        {
            Mp3Step(lk, song, songGen, pcm);
            continue;
        }
        if (song)
        {
            lk.unlock();
            song.reset(), songGen = ~0u;
            lk.lock();
            continue;
        }
        // eight interleave rows per read
        const uint32_t gen = g.gen, row = g.interleave * g.channels;
        const uint32_t bytes = std::min(8 * row, g.body - g.readPos);
        const uint64_t at = g.base + kHeader + g.readPos;
        lk.unlock();
        raw.resize(bytes);
        const bool ok = bytes != 0 && hal::DiscRead(at, raw.data(), bytes);
        lk.lock();
        if (gen != g.gen)
            continue; // a new play (or a stop) while reading
        if (!ok)
        {
            Log("pbgm: read failed at %llu (+%u)", (unsigned long long)at, bytes);
            g.eof = true;
            continue;
        }
        const uint32_t rows = bytes / row, perRow = g.interleave / 16 * 28;
        pcm.resize(size_t(perRow) * 2);
        for (uint32_t r = 0; r < rows; r++)
        {
            for (uint32_t c = 0; c < 2; c++)
            {
                const uint32_t src = std::min(c, g.channels - 1);
                const uint8_t* p = raw.data() + r * row + src * g.interleave;
                int16_t blk[28];
                Adpcm h = g.hist[src];
                for (uint32_t b = 0; b < g.interleave / 16; b++)
                {
                    DecodeBlock(p + b * 16, h, blk);
                    for (uint32_t i = 0; i < 28; i++)
                        pcm[(b * 28 + i) * 2 + c] = blk[i];
                }
                if (c == src)
                    g.hist[src] = h;
            }
            for (uint32_t i = 0; i < perRow; i++)
            {
                const uint32_t w = (g.rHead + g.rCount) % kRing;
                g.ring[w * 2] = pcm[i * 2], g.ring[w * 2 + 1] = pcm[i * 2 + 1];
                g.rCount++;
            }
        }
        g.readPos += rows * row;
        if (g.readPos + row > g.body) // end of the pass
        {
            if (g.loop)
                g.readPos = 0, g.hist[0] = g.hist[1] = {};
            else
                g.eof = true;
        }
    }
}

void StopLocked()
{
    g.gen++;
    g.active = false, g.fadeRate = 0;
    g.rHead = g.rCount = 0;
}

// The audio thread: n 48 kHz frames, Catmull-Rom from the source rate.
void Pull(int16_t* out, uint32_t frames)
{
    std::lock_guard lk(g.lock);
    if (!g.active || g.paused)
    {
        memset(out, 0, size_t(frames) * 4);
        return;
    }
    const uint32_t step = uint32_t((uint64_t(g.rate) << 16) / 48000);
    bool consumed = false;
    for (uint32_t f = 0; f < frames; f++)
    {
        if (++g.fadeTick >= 480) // pdistr's 10 ms fade alarm
        {
            g.fadeTick = 0;
            if (g.fadeRate)
            {
                g.level += g.fadeRate;
                if (g.level > 0x7FFF)
                    g.level = 0x8000, g.fadeRate = 0;
                else if (g.level <= 0)
                {
                    g.level = 0;
                    StopLocked();
                    memset(out + f * 2, 0, size_t(frames - f) * 4);
                    break;
                }
            }
        }
        g.phase += step;
        while (g.phase >= 0x10000)
        {
            if (g.rCount == 0)
            {
                if (g.eof) // a one-shot played out
                {
                    g.ended = true;
                    g.active = false;
                }
                g.phase = 0x10000; // starved: hold until the decoder catches up
                break;
            }
            g.phase -= 0x10000;
            memmove(g.tap[0], g.tap[1], sizeof g.tap[0] * 3);
            g.tap[3][0] = g.ring[g.rHead * 2], g.tap[3][1] = g.ring[g.rHead * 2 + 1];
            g.rHead = (g.rHead + 1) % kRing, g.rCount--;
            g.played++, consumed = true;
        }
        if (!g.active)
        {
            memset(out + f * 2, 0, size_t(frames - f) * 4);
            break;
        }
        const int32_t t = std::min<int32_t>(g.phase, 0xFFFF);
        int32_t s[2];
        for (int c = 0; c < 2; c++)
        {
            const int64_t p0 = g.tap[0][c], p1 = g.tap[1][c], p2 = g.tap[2][c], p3 = g.tap[3][c];
            // between p1 and p2 at t / 65536
            const int64_t a = -p0 + 3 * p1 - 3 * p2 + p3, b = 2 * p0 - 5 * p1 + 4 * p2 - p3, cc = -p0 + p2;
            int64_t v = ((((a * t >> 16) + b) * t >> 16) + cc) * t >> 16;
            v = (v + 2 * p1) / 2;
            v = v * g.volume >> 15;
            s[c] = int32_t(v * g.level >> 15);
        }
        if (g.mono)
            s[0] = s[1] = (s[0] + s[1]) / 2;
        out[f * 2] = int16_t(std::clamp(s[0], -0x8000, 0x7FFF));
        out[f * 2 + 1] = int16_t(std::clamp(s[1], -0x8000, 0x7FFF));
    }
    if (consumed)
        g.wake.notify_one();
}

void Play(const uint8_t* s, uint32_t ssize)
{
    uint32_t w[4];
    memcpy(w, s, sizeof w);
    char path[0x71]{};
    memcpy(path, s + 0x10, std::min<uint32_t>(ssize > 0x10 ? ssize - 0x10 : 0, 0x70));
    uint64_t base = 0, size = 0;
    uint8_t h[kHeader];
    if (!hal::DiscLocate(path, w[0], w[1], base, size) || size < kHeader || !hal::DiscRead(base, h, kHeader))
    {
        Log("pbgm: play \"%s\" sector %u bytes %u: not on the disc", path, w[0], w[1]);
        return;
    }
    uint32_t hw[10];
    memcpy(hw, h, sizeof hw);
    if (memcmp(h, "SShd", 4) || memcmp(h + 0x20, "SSbd", 4) || hw[2] != 0x10 || hw[4] < 1 || hw[4] > 2 ||
        hw[5] == 0 || hw[5] % 16 || hw[3] < 8000 || hw[3] > 96000)
    {
        Log("pbgm: play \"%s\" sector %u: unsupported stream (codec %X, %u Hz, %u channels, interleave %X)", path,
            w[0], hw[2], hw[3], hw[4], hw[5]);
        return;
    }
    static uint64_t standIn = ~0ull;
    if (standIn == ~0ull)
    {
        uint32_t bytes = 0;
        if (!hal::DiscVolumeWhere(hal::Mp3StandIn(), standIn, bytes))
            standIn = 0;
    }
    const int mp3 = base == standIn ? hal::Mp3Take() : -1;
    std::lock_guard lk(g.lock);
    StopLocked();
    g.mp3 = mp3;
    g.base = base, g.loop = w[2] != 0;
    g.rate = hw[3], g.channels = hw[4], g.interleave = hw[5];
    g.body = uint32_t(std::min<uint64_t>(hw[9], size - kHeader));
    g.passFrames = uint64_t(g.body / (16 * g.channels)) * 28;
    g.readPos = 0, g.hist[0] = g.hist[1] = {}, g.eof = false;
    g.active = g.valid = true, g.ended = false, g.paused = false;
    g.played = 0, g.phase = 0, g.fadeTick = 0;
    memset(g.tap, 0, sizeof g.tap);
    g.level = 0x8000, g.fadeRate = 0;
    if (mp3 >= 0)
    {
        g.rate = 44100, g.passFrames = 0; // the decoder sets them once the song is open
        Log("pbgm: play mp3 song %d%s", mp3, g.loop ? " (loop)" : "");
        g.wake.notify_one();
        return;
    }
    static int logged;
    if (logged++ < 40)
        Log("pbgm: play \"%s\" sector %u bytes %u%s: %u Hz, %u channels, %.1f s", path, w[0], w[1],
            g.loop ? " (loop)" : "", g.rate, g.channels, double(g.passFrames) / g.rate);
    g.wake.notify_one();
}

int32_t Fixed(const void* send)
{
    int32_t v;
    memcpy(&v, send, 4);
    return v;
}

int Pbgm(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    const uint8_t* s = static_cast<const uint8_t*>(send);
    if (fno == 1 && s && ssize >= 0x10)
        Play(s, ssize);
    else if (fno == 8)
    {
        uint32_t r[16]{};
        {
            std::lock_guard lk(g.lock);
            if (g.valid)
            {
                const uint64_t pass = g.passFrames ? g.played / g.passFrames : 0;
                const uint64_t at = g.ended ? g.passFrames : g.played - pass * g.passFrames;
                const uint64_t us = at * 1000000 / g.rate;
                memcpy(r, &us, 8), memcpy(r + 2, &at, 8);
                r[4] = uint32_t(g.ended ? 0 : pass), r[5] = g.ended ? 1 : 0;
            }
        }
        if (recv)
            memcpy(recv, r, std::min<uint32_t>(rsize, sizeof r));
        return 0;
    }
    else
    {
        std::lock_guard lk(g.lock);
        switch (fno)
        {
        case 2:
            StopLocked();
            break;
        case 3:
            if (s && ssize >= 4)
                g.fadeRate = Fixed(s);
            break;
        case 4:
            if (s && ssize >= 4)
                g.volume = std::clamp(Fixed(s), 0, 0x8000);
            break;
        case 5:
            if (s && ssize >= 4)
                g.fadeRate = 0, g.level = std::clamp(Fixed(s), 0, 0x8000);
            break;
        case 6:
            g.paused = true;
            break;
        case 7:
            g.paused = false;
            break;
        case 9:
            if (s && ssize >= 4)
                g.mono = Fixed(s) != 0;
            break;
        default:
            LOG_ONCE("pbgm: function %u ignored", fno);
        }
    }
    if (recv && rsize)
        memset(recv, 0, rsize);
    return 0;
}
}

void hal::BgmInit()
{
    RegisterRpcServer(0x5042474D, Pbgm);
    std::thread(Decoder).detach();
    hal::spu2::SetMusic(Pull);
}
