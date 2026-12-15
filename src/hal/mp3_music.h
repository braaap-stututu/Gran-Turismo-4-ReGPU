// Your own songs: mp3 files in the "mp3" folder beside the exe join the World Map Jukebox's Library, so the
// game's own Race and Slideshow playlists can take them like any of its songs (src/hal/mp3_music.cpp).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace hal
{
// Reads the folder and the songs' tags; the game asks for them when it loads its song table.
void Mp3Start(const std::filesystem::path& dir);

// The song the game asked for last (gt4_mp3_arm), -1 for none. The stream server plays it in place of the
// stand-in file the game was given to open.
int Mp3Take(); // the song the next stand-in play is for, then none
const char* Mp3StandIn(); // the stand-in's path in GT4.VOL

// One song, decoded as it plays (Windows Media Foundation): 16-bit frames, stereo.
class Mp3Stream
{
public:
    static std::unique_ptr<Mp3Stream> Open(int song);
    virtual ~Mp3Stream() = default;
    virtual uint32_t Rate() const = 0;
    virtual uint64_t Frames() const = 0; // the song's length, 0 when not known
    virtual uint32_t Read(int16_t* stereo, uint32_t frames) = 0; // 0 at the end
    virtual bool Rewind() = 0;
};
}
