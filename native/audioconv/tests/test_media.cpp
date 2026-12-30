// Readers, writers and trims, on files built in memory. Real files and FFmpeg
// comparisons are in convert_test.py.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "check.hpp"
#include "media_pipeline.hpp"
#include "source.hpp"
#include "writers.hpp"

using namespace audioconv;

namespace {

struct TempPath {
    std::string path;
    TempPath() {
        const char* dir = std::getenv("TMPDIR");
        path = std::string(dir && *dir ? dir : "/tmp") + "/audioconv-media-XXXXXX";
        const int fd = ::mkstemp(path.data());
        if (fd >= 0) ::close(fd);
    }
    ~TempPath() { std::remove(path.c_str()); }
};

Bytes slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

void store(const std::string& path, ByteView data) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(data.data()),
                                                static_cast<std::streamsize>(data.size()));
}

template <typename Function>
std::string message_of(Function function) {
    try {
        function();
    } catch (const ConvertError& error) {
        return error.what();
    }
    return "";
}

Bytes packet(std::size_t index) { return Bytes(10 + index % 7, static_cast<std::uint8_t>(index)); }

const Bytes kAacLc44100Stereo = {0x12, 0x10};

// 100 AAC packets with 1,024 start samples and `length` audible ones.
Bytes make_m4a(std::int64_t length) {
    TempPath temp;
    OutputFile out(temp.path);
    M4aWriter writer(out, 256, 100, 1);
    for (std::size_t i = 0; i < 100; ++i) writer.add(packet(i), 1024);
    writer.finish({aac_sample_entry(kAacLc44100Stereo, 44100, 2, 128000), 44100, 1024}, length);
    out.commit();
    return slurp(temp.path);
}

void element(Bytes& out, std::uint32_t id, const Bytes& body, bool unknown_size = false) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        if (id >> shift) put_u8(out, id >> shift & 0xFF);
    }
    put_u32(out, unknown_size ? 0x1FFFFFFF : 0x10000000 | body.size());
    put_bytes(out, body);
}

// Opus: 20 ms packets, 312 samples of pre-skip, `discard_ns` cut from the last block.
Bytes make_webm(int packets, std::uint32_t discard_ns, bool unknown_sizes) {
    Bytes head;
    put_text(head, "OpusHead");
    for (const int byte : {1, 2, 0x38, 0x01, 0x80, 0xBB, 0, 0, 0, 0, 0}) put_u8(head, byte);
    Bytes codec;
    put_text(codec, "A_OPUS");
    Bytes entry, tracks, cluster, segment, file;
    element(entry, 0xD7, {1});
    element(entry, 0x83, {2});
    element(entry, 0x86, codec);
    element(entry, 0x63A2, head);
    element(tracks, 0xAE, entry);
    for (int i = 0; i < packets; ++i) {
        Bytes block = {0x81, 0, 0, 0, 0xFC, static_cast<std::uint8_t>(i), 1, 2};
        if (i + 1 < packets) {
            element(cluster, 0xA3, block);
            element(cluster, 0xA3, {0x82, 0, 0, 0, 0xFC});  // another track's block
        } else {
            Bytes group, discard;
            element(group, 0xA1, block);
            put_u32(discard, discard_ns);
            element(group, 0x75A2, discard);
            element(cluster, 0xA0, group);
        }
    }
    element(segment, 0x1654AE6B, tracks);
    element(segment, 0x1F43B675, cluster, unknown_sizes);
    element(file, 0x1A45DFA3, {});
    element(file, 0x18538067, segment, unknown_sizes);
    return file;
}

}  // namespace

TEST(rescale_rounds_and_does_not_overflow) {
    CHECK_EQ(rescale(1024, 1'000'000, 44100), 23220);
    CHECK_EQ(rescale(3, 1, 2), 2);
    CHECK_EQ(rescale(100LL * 3600 * 48000, 1'000'000'000, 48000), 100LL * 3600 * 1'000'000'000);
}

TEST(opus_durations) {
    CHECK_EQ(opus_packet_duration(Bytes{0xFC}), 960u);             // CELT 20 ms
    CHECK_EQ(opus_packet_duration(Bytes{0xE0}), 120u);             // CELT 2.5 ms
    CHECK_EQ(opus_packet_duration(Bytes{0x18}), 2880u);            // SILK 60 ms
    CHECK_EQ(opus_packet_duration(Bytes{0x68}), 960u);             // hybrid 20 ms
    CHECK_EQ(opus_packet_duration(Bytes{0xFD}), 1920u);            // two frames
    CHECK_EQ(opus_packet_duration(Bytes{0xFF, 0x03}), 2880u);      // three frames
    CHECK_EQ(opus_packet_duration(Bytes{0xFF}), 0u);
}

TEST(aac_configuration) {
    const AacConfig stereo = parse_aac_config(kAacLc44100Stereo);
    CHECK_EQ(stereo.object_type, 2u);
    CHECK_EQ(stereo.sample_rate, 44100u);
    CHECK_EQ(stereo.channels, 2u);
    CHECK_EQ(parse_aac_config(Bytes{0x13, 0x88}).sample_rate, 22050u);
    CHECK(!message_of([] { parse_aac_config(Bytes{0x12}); }).empty());
    CHECK(!message_of([] { parse_aac_config(Bytes{0x17, 0x90}); }).empty());  // reserved rate
}

TEST(trimmer_cuts_start_and_end_across_chunks) {
    Trimmer trimmer(3, 4, 2);
    const std::vector<std::int16_t> pcm = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4};
    CHECK_EQ(trimmer.cut(Samples(pcm).first(4)).size(), 0u);
    const Samples middle = trimmer.cut(Samples(pcm).subspan(4));
    CHECK_EQ(middle.size(), 4u);
    CHECK_EQ(middle[0], 3);
    CHECK_EQ(trimmer.missing(), 2);
    CHECK_EQ(trimmer.cut(pcm).size(), 4u);
    CHECK_EQ(trimmer.cut(pcm).size(), 0u);
    CHECK_EQ(trimmer.missing(), 0);
}

TEST(wav_file_bytes) {
    TempPath temp;
    {
        OutputFile out(temp.path);
        WavWriter writer(out);
        writer.begin(44100, 2);
        writer.write(std::vector<std::int16_t>{1, -2});
        writer.finish();
        out.commit();
    }
    const Bytes expected = {'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
                            1, 0, 2, 0, 0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a',
                            4, 0, 0, 0, 1, 0, 0xFE, 0xFF};
    CHECK(slurp(temp.path) == expected);
}

TEST(output_is_only_there_after_commit) {
    TempPath temp;
    store(temp.path, Bytes{9});
    {
        OutputFile out(temp.path);
        out.write(Bytes(300'000, 1));
    }
    CHECK_EQ(slurp(temp.path).size(), 1u);  // an abandoned conversion leaves the old file alone
    CHECK(!std::ifstream(temp.path + ".part").good());
    OutputFile out(temp.path);
    out.write(Bytes(10, 1));
    out.write(Bytes(300'000, 2));
    out.write_at(1, Bytes{7});
    out.commit();
    const Bytes data = slurp(temp.path);
    CHECK_EQ(data.size(), 300'010u);
    CHECK_EQ(int{data[1]}, 7);
    CHECK_EQ(int{data[10]}, 2);
}

TEST(m4a_round_trip) {
    TempPath temp;
    store(temp.path, make_m4a(100'000));
    const AudioSource source = open_source(temp.path);
    CHECK_EQ(source.packets.size(), 100u);
    CHECK_EQ(source.start_skip, 1024);
    CHECK_EQ(source.length, 100'000);
    CHECK_EQ(source.total, 102'400);
    CHECK_EQ(source.sample_rate, 44100u);
    CHECK(source.config == kAacLc44100Stereo);
    CHECK(source.mp4_sample_entry == aac_sample_entry(kAacLc44100Stereo, 44100, 2, 128000));
    for (std::size_t i = 0; i < 100; ++i) CHECK(source.read_packet(i) == packet(i));
}

TEST(m4a_index_that_outgrows_its_room_is_an_error) {
    TempPath temp;
    OutputFile out(temp.path);
    M4aWriter writer(out, 0, 1, 1);
    for (std::size_t i = 0; i < 1000; ++i) writer.add(packet(i), 1024);
    CHECK(!message_of([&] { writer.finish({{}, 44100, 0}, 1000); }).empty());
}

TEST(webm_trims) {
    for (const bool unknown_sizes : {false, true}) {
        TempPath temp;
        store(temp.path, make_webm(50, 13'500'000, unknown_sizes));
        const AudioSource source = open_source(temp.path);
        CHECK(source.codec == SourceCodec::Opus);
        CHECK_EQ(source.packets.size(), 50u);
        CHECK_EQ(source.start_skip, 312);
        CHECK_EQ(source.length, 50 * 960 - 312 - 648);
        CHECK(source.read_packet(3) == (Bytes{0xFC, 3, 1, 2}));
    }
}

// Damaged downloads must end in an error or in packets that lie inside the
// file. The sanitizer build in CI turns any memory error into a failure.
TEST(damaged_files_never_read_outside_the_file) {
    TempPath temp;
    for (const Bytes& good : {make_m4a(100'000), make_webm(50, 13'500'000, false), make_webm(50, 0, true)}) {
        std::uint32_t random = 1;
        const auto next = [&random] { return random = random * 1664525u + 1013904223u, random >> 8; };
        // The packets are at the end; damage goes to the structure.
        const std::size_t structure = std::min<std::size_t>(good.size(), 1700);
        for (int round = 0; round < 3000; ++round) {
            Bytes bad = good;
            if (round % 4 == 0) bad.resize(next() % good.size());
            for (int i = round % 3; i >= 0; --i) {
                const std::size_t at = next() % structure;
                if (at < bad.size()) bad[at] = static_cast<std::uint8_t>(round % 5 ? next() : 0xFF);
            }
            store(temp.path, bad);
            message_of([&] {
                const AudioSource source = open_source(temp.path);
                CHECK(source.length > 0);
                for (const Packet& p : source.packets) CHECK(p.offset + p.size <= bad.size());
            });
        }
    }
}
