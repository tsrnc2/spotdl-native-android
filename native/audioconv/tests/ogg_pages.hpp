// Takes Ogg files apart and checks every page. Shares no code with src/ogg.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct OggPages {
    struct Page {
        std::int64_t granule = 0;
        std::size_t packets_ended = 0;  // up to and including this page
    };
    std::uint32_t serial = 0;
    std::vector<Page> pages;
    std::vector<std::vector<std::uint8_t>> packets;
    std::string problem;  // the first one found
};

inline OggPages read_ogg(const std::vector<std::uint8_t>& file) {
    OggPages out;
    const auto wrong = [&out](const std::string& what) {
        if (out.problem.empty()) out.problem = "page " + std::to_string(out.pages.size()) + ": " + what;
    };
    const auto number = [&file](std::size_t at, int bytes) {
        std::uint64_t value = 0;
        for (int i = bytes; i-- > 0;) value = value << 8 | file[at + static_cast<std::size_t>(i)];
        return value;
    };
    std::vector<std::uint8_t> packet;
    bool open = false;
    std::int64_t previous = 0;
    for (std::size_t at = 0; at < file.size();) {
        if (file.size() - at < 27 || number(at, 4) != 0x5367674F || file[at + 4] != 0) return wrong("no page header"), out;
        const std::size_t segments = file[at + 26], body = at + 27 + segments;
        std::size_t end = body;
        for (std::size_t i = at + 27; i < body && i < file.size(); ++i) end += file[i];
        if (body > file.size() || end > file.size()) return wrong("cut short"), out;
        std::uint32_t crc = 0;
        for (std::size_t i = at; i < end; ++i) {
            const std::uint32_t byte = i >= at + 22 && i < at + 26 ? 0u : file[i];
            for (int bit = 7; bit >= 0; --bit) crc = crc << 1 ^ ((crc >> 31 ^ (byte >> bit & 1u)) ? 0x04C11DB7u : 0u);
        }
        if (crc != number(at + 22, 4)) wrong("checksum");
        const unsigned flags = file[at + 5];
        const auto serial = static_cast<std::uint32_t>(number(at + 14, 4));
        if (out.pages.empty()) out.serial = serial;
        if (serial != out.serial || number(at + 18, 4) != out.pages.size()) wrong("number");
        if (flags != ((open ? 1u : 0u) | (out.pages.empty() ? 2u : 0u) | (end == file.size() ? 4u : 0u))) wrong("flags");
        const std::size_t before = out.packets.size();
        for (std::size_t segment = at + 27, from = body; segment < body; from += file[segment++]) {
            packet.insert(packet.end(), file.begin() + static_cast<std::ptrdiff_t>(from),
                          file.begin() + static_cast<std::ptrdiff_t>(from + file[segment]));
            open = file[segment] == 255;
            if (!open) {
                out.packets.push_back(packet);
                packet.clear();
            }
        }
        const auto granule = static_cast<std::int64_t>(number(at + 6, 8));
        if (out.packets.size() == before ? granule != -1 : granule < previous) wrong("position");
        if (granule != -1) previous = granule;
        out.pages.push_back({granule, out.packets.size()});
        at = end;
    }
    if (open) wrong("the last packet does not end");
    return out;
}
