#pragma once
// Read-only ISO 9660 access to the user's own GT4 disc image: an .iso, or a .chd (MAME's compressed disc
// image, chdman createdvd), read through libchdr (src/disc/chd_image.cpp). The port reads game data straight
// from the image; nothing from the disc is ever bundled.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class IsoImage
{
public:
    struct Entry
    {
        std::string name; // without the ";1" version suffix
        uint64_t offset = 0; // byte offset in the image
        uint32_t size = 0;
        bool directory = false;
    };

    bool Open(const std::filesystem::path& path);
    IsoImage();
    ~IsoImage();

    const std::string& VolumeId() const { return volumeId_; }
    // A file or directory by path ("CORE.GT4", "DIR/FILE.EXT"); case-insensitive.
    std::optional<Entry> Find(const std::string& path);
    std::vector<Entry> List(const Entry& dir);
    bool Read(uint64_t offset, void* out, size_t size); // any thread
    // the same through a file handle of its own, for a thread loading much at once: one handle's reads wait for each other
    bool ReadBehind(uint64_t offset, void* out, size_t size);
    std::vector<uint8_t> ReadFile(const Entry& file);
    uint64_t Size() const { return size_; } // the image's length in bytes

    // Mods (src/hal/disc_mods.cpp): every read passes through this once it is set, to have replaced bytes put in;
    // bytes past the image's end read as zeros first, where the mods keep their files. Set before the game reads.
    using Overlay = void (*)(uint64_t offset, void* out, size_t size);
    void SetOverlay(Overlay overlay) { overlay_ = overlay; }

private:
    void* file_ = nullptr;   // HANDLEs
    void* behind_ = nullptr;
    std::string volumeId_;
    Entry root_;
    uint64_t size_ = 0;
    struct Chd; // a .chd's reader, when the image is one (src/disc/chd_image.cpp)
    struct ChdClose
    {
        void operator()(Chd* chd) const;
    };
    std::unique_ptr<Chd, ChdClose> chd_;
    bool OpenChd(void* file); // takes the file handle, sets size_
    bool ReadChd(uint64_t offset, void* out, size_t size);
    bool ReadRaw(void* file, uint64_t offset, void* out, size_t size);
    Overlay overlay_ = nullptr;
    bool ReadOverlaid(void* file, uint64_t offset, void* out, size_t size);
};
