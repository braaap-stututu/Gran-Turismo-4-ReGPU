#pragma once
// Read-only ISO 9660 access to the user's own GT4 disc image. The port reads game data straight from
// the image (or an extracted folder later); nothing from the disc is ever bundled.
#include <cstdint>
#include <filesystem>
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
    ~IsoImage();

    const std::string& VolumeId() const { return volumeId_; }
    // A file or directory by path ("CORE.GT4", "DIR/FILE.EXT"); case-insensitive.
    std::optional<Entry> Find(const std::string& path);
    std::vector<Entry> List(const Entry& dir);
    bool Read(uint64_t offset, void* out, size_t size); // any thread
    // the same through a file handle of its own, for a thread loading much at once: one handle's reads wait for each other
    bool ReadBehind(uint64_t offset, void* out, size_t size);
    std::vector<uint8_t> ReadFile(const Entry& file);

private:
    void* file_ = nullptr;   // HANDLEs
    void* behind_ = nullptr;
    std::string volumeId_;
    Entry root_;
};
