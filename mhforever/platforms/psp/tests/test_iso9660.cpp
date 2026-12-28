#include "iso9660.hpp"

#include "check.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kSector = mhf::psp::IsoImage::kSectorSize;

void put_le32_both(std::uint8_t* p, std::uint32_t v) { // ISO9660 "both-endian" 32-bit field
    for (int i = 0; i < 4; ++i) {
        p[i] = static_cast<std::uint8_t>(v >> (8 * i));
        p[7 - i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

std::size_t put_record(std::uint8_t* p, std::uint32_t lba, std::uint32_t size, bool dir, const std::string& name) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    p[0] = static_cast<std::uint8_t>(length);
    put_le32_both(p + 2, lba);
    put_le32_both(p + 10, size);
    p[25] = dir ? 0x02 : 0x00;
    p[32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(p + 33, name.data(), name.size());
    return length;
}

// Builds a tiny image: /PSP_GAME/USRDIR/DATA.BIN containing "hello world!".
std::vector<std::uint8_t> build_image() {
    std::vector<std::uint8_t> image(24 * kSector, 0);
    std::uint8_t* pvd = &image[16 * kSector];
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    put_record(pvd + 156, 20, kSector, true, std::string(1, '\0'));

    auto dir = [&](std::uint32_t lba, std::uint32_t parent, const std::string& child, std::uint32_t child_lba,
                   std::uint32_t child_size, bool child_dir) {
        std::uint8_t* p = &image[lba * kSector];
        p += put_record(p, lba, kSector, true, std::string(1, '\0'));
        p += put_record(p, parent, kSector, true, std::string(1, '\1'));
        return p + put_record(p, child_lba, child_size, child_dir, child);
    };
    dir(20, 20, "PSP_GAME", 21, kSector, true);
    dir(21, 20, "USRDIR", 22, kSector, true);
    auto* duplicate = dir(22, 21, "Data.Bin;1", 23, 12, false);
    put_record(duplicate, 23, 5, false, "DATA.BIN;2");
    std::memcpy(&image[23 * kSector], "hello world!", 12);
    return image;
}

} // namespace

int main() {
    const auto path = std::filesystem::temp_directory_path() / "mhf_test_iso9660.iso";
    {
        const auto image = build_image();
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(image.data()),
                                                     static_cast<std::streamsize>(image.size()));
    }
    {
        mhf::psp::IsoImage iso{path};
        MHF_CHECK(iso.entries().size() == 4);
        MHF_CHECK(iso.entries().at(2).path == "/PSP_GAME/USRDIR/Data.Bin");
        MHF_CHECK(iso.entries().at(3).path == "/PSP_GAME/USRDIR/DATA.BIN");
        const auto directory = iso.find("/psp_game/UsrDir");
        MHF_CHECK(directory && directory->is_directory);
        const auto entry = iso.find("/psp_game/usrdir/data.bin");
        MHF_CHECK(entry.has_value());
        if (entry) {
            MHF_CHECK(entry->lba == 23);
            MHF_CHECK(entry->size == 12);
            const auto bytes = iso.read_file(*entry, 6, 6);
            MHF_CHECK(std::string(bytes.begin(), bytes.end()) == "world!");
            bool threw = false;
            try {
                (void)iso.read_file(*entry, 8, 8);
            } catch (const std::exception&) {
                threw = true;
            }
            MHF_CHECK(threw);
        }
        MHF_CHECK(!iso.find("/PSP_GAME/SYSDIR/EBOOT.BIN").has_value());
    }
    const auto put = [&path](const std::vector<std::uint8_t>& image, std::size_t size) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(size));
    };
    {
        // A copy that stopped: it opens, and says that a file is not all there.
        const auto image = build_image();
        put(image, image.size());
        const mhf::psp::IsoImage whole{path};
        MHF_CHECK(whole.needed_size() == 23 * kSector + 12 && whole.needed_size() <= whole.image_size());
        put(image, 23 * kSector + 5);
        mhf::psp::IsoImage cut{path};
        MHF_CHECK(cut.needed_size() > cut.image_size());
    }
    {
        // The drive goes away while the image is open, and comes back: with the same image it reads on, with another not.
        const auto image = build_image();
        put(image, image.size());
        mhf::psp::IsoImage iso{path};
        const auto entry = iso.find("/PSP_GAME/USRDIR/Data.Bin");
        const auto reads = [&] {
            try {
                const auto bytes = iso.read_file(*entry, 0, 5);
                return std::string(bytes.begin(), bytes.end()) == "hello";
            } catch (const mhf::psp::ImageReadError&) {
                return false;
            }
        };
        MHF_CHECK(entry && reads());
        put(image, 0);
        MHF_CHECK(!reads() && !reads());
        put(image, image.size());
        MHF_CHECK(reads());
        put(image, 0);
        MHF_CHECK(!reads());
        auto other = image;
        other[16 * kSector + 40] = 'x'; // the volume's name
        put(other, other.size());
        MHF_CHECK(!reads());
        put(image, image.size());
        MHF_CHECK(reads());
    }
    {
        // A directory full of records that lead back to it: read once, not a million million times.
        auto image = build_image();
        std::uint8_t* p = &image[22 * kSector];
        for (int i = 0; i < 20; ++i) p += put_record(p, 22, kSector, true, "LOOP" + std::to_string(i));
        put(image, image.size());
        const mhf::psp::IsoImage iso{path};
        MHF_CHECK(iso.entries().size() < 100);
    }
    {
        // Bytes of its tables changed: it opens or throws, in any case soon.
        const auto image = build_image();
        std::uint32_t random = 1;
        const auto next = [&random](std::uint32_t below) { return (random = random * 1664525u + 1013904223u) / 65536u % below; };
        for (int round = 0; round < 2000; ++round) {
            auto damaged = image;
            for (std::uint32_t k = next(5) + 1; k > 0; --k) {
                const std::uint32_t sector = next(5) == 0 ? 16 : 20 + next(3);
                damaged[sector * kSector + (sector == 16 ? 156 : 0) + next(sector == 16 ? 34 : 160)] = static_cast<std::uint8_t>(next(256));
            }
            put(damaged, next(4) == 0 ? next(static_cast<std::uint32_t>(damaged.size())) : damaged.size());
            try {
                mhf::psp::IsoImage iso{path};
                for (const auto& entry : iso.entries()) {
                    if (!entry.is_directory) (void)iso.read_file(entry, 0, entry.size);
                }
            } catch (const std::exception&) {
            }
        }
    }
    std::filesystem::remove(path);

    bool rejected = false;
    const auto bogus = std::filesystem::temp_directory_path() / "mhf_test_not_iso.bin";
    std::ofstream(bogus, std::ios::binary).write(std::string(20 * kSector, 'x').data(), 20 * kSector);
    try {
        mhf::psp::IsoImage iso{bogus};
    } catch (const std::exception&) {
        rejected = true;
    }
    std::filesystem::remove(bogus);
    MHF_CHECK(rejected);
    return mhf::test::finish("test_iso9660");
}
