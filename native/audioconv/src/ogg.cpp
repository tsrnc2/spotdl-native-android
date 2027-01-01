#include "ogg.hpp"

#include <algorithm>
#include <array>

#include "version.hpp"

namespace audioconv {
namespace {

constexpr std::size_t kMaxSegments = 255;
constexpr std::size_t kSegment = 255;

constexpr std::array<std::uint32_t, 256> crc_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t value = i << 24;
        for (int bit = 0; bit < 8; ++bit) value = value << 1 ^ (value >> 31 ? 0x04C11DB7u : 0u);
        table[i] = value;
    }
    return table;
}
constexpr auto kCrc = crc_table();

}  // namespace

std::uint32_t ogg_crc(ByteView data, std::uint32_t crc) {
    for (const std::uint8_t byte : data) crc = crc << 8 ^ kCrc[crc >> 24 ^ byte];
    return crc;
}

void OggWriter::add(ByteView packet, std::int64_t granule) {
    // A packet is split only when it does not fit an empty page.
    const std::size_t segments = packet.size() / kSegment + 1;
    if (page_done_ || (!lacing_.empty() && lacing_.size() + segments > kMaxSegments)) emit(false, false);
    for (bool ended = false; !ended;) {
        if (lacing_.size() == kMaxSegments) emit(true, false);
        const ByteView segment = packet.first(std::min(packet.size(), kSegment));
        packet = packet.subspan(segment.size());
        lacing_.push_back(static_cast<std::uint8_t>(segment.size()));
        put_bytes(body_, segment);
        ended = segment.size() < kSegment;  // a full segment is always followed by another one
    }
    granule_ = granule;
    page_done_ = granule - page_start_ >= page_length_;
}

void OggWriter::finish() {
    if (lacing_.empty()) throw ConvertError("internal error: an Ogg stream without packets");
    emit(false, true);
}

void OggWriter::emit(bool packet_goes_on, bool last) {
    Bytes page;
    page.reserve(27 + lacing_.size() + body_.size());
    put_text(page, "OggS");
    put_le(page, 0, 1);
    put_le(page, (continued_ ? 1u : 0u) | (sequence_ == 0 ? 2u : 0u) | (last ? 4u : 0u), 1);
    put_le(page, static_cast<std::uint64_t>(granule_), 8);
    put_le(page, serial_, 4);
    put_le(page, sequence_++, 4);
    put_le(page, 0, 4);  // the checksum counts as zero while it is calculated
    put_le(page, lacing_.size(), 1);
    put_bytes(page, lacing_);
    put_bytes(page, body_);
    const std::uint32_t crc = ogg_crc(page);
    for (std::size_t i = 0; i < 4; ++i) page[22 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
    out_.write(page);

    if (granule_ != kNoPacketEnds) page_start_ = granule_;
    granule_ = kNoPacketEnds;
    continued_ = packet_goes_on;
    page_done_ = false;
    lacing_.clear();
    body_.clear();
}

Bytes opus_head(ByteView codec_private) {
    const auto damaged = [] { return ConvertError("the input file is damaged: Opus header"); };
    constexpr std::string_view kMagic = "OpusHead";
    if (codec_private.size() < 19 || !std::equal(kMagic.begin(), kMagic.end(), codec_private.begin())) throw damaged();
    const std::size_t channels = codec_private[9];
    const unsigned mapping = codec_private[18];
    // The upper half of the version byte changes when old readers can no longer read the stream.
    if (codec_private[8] >> 4 != 0 || channels == 0 || (mapping == 0 && channels > 2)) throw damaged();
    // These have a table with one byte per channel. Others, such as 3 for ambisonics, are laid out differently.
    if (mapping > 2 && mapping != 255) throw ConvertError("this kind of Opus surround sound", ExitCode::NotAvailable);
    const std::size_t size = mapping == 0 ? 19 : 21 + channels;
    if (codec_private.size() < size) throw damaged();
    return Bytes(codec_private.begin(), codec_private.begin() + static_cast<std::ptrdiff_t>(size));
}

Bytes opus_head(std::uint32_t channels, std::uint32_t pre_skip, std::uint32_t input_rate) {
    Bytes head;
    put_text(head, "OpusHead");
    put_le(head, 1, 1);
    put_le(head, channels, 1);
    put_le(head, pre_skip, 2);
    put_le(head, input_rate, 4);  // for information only
    put_le(head, 0, 2);           // gain
    put_le(head, 0, 1);           // mono or stereo
    return head;
}

Bytes empty_comment() {
    const std::string vendor = std::string("audioconv ") + kVersion;
    Bytes comment;
    put_le(comment, vendor.size(), 4);
    put_text(comment, vendor);
    put_le(comment, 0, 4);
    return comment;
}

Bytes opus_tags() {
    Bytes tags;
    put_text(tags, "OpusTags");
    put_bytes(tags, empty_comment());
    return tags;
}

}  // namespace audioconv
