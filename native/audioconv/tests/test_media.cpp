// Readers, writers and trims, on files built in memory. Real files and FFmpeg
// comparisons are in convert_test.py.
#ifndef __ANDROID__
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstring>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "check.hpp"
#include "media_pipeline.hpp"
#include "ogg_pages.hpp"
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

// AAC packets, 100 if not stated, with 1,024 start samples and `length` audible ones.
Bytes make_m4a(std::int64_t length, std::size_t packets = 100) {
    TempPath temp;
    OutputFile out(temp.path);
    M4aWriter writer(out, 256, packets, 1);
    for (std::size_t i = 0; i < packets; ++i) writer.add(packet(i), 1024);
    writer.finish({aac_sample_entry(kAacLc44100Stereo, 44100, 2, 128000), 44100, 1024}, length);
    out.commit();
    return slurp(temp.path);
}

// Overwrites four bytes, counted from the name of the first box called `box`.
void patch(Bytes& file, std::string_view box, std::size_t at, std::uint32_t value) {
    const auto found = std::search(file.begin(), file.end(), box.begin(), box.end());
    CHECK(found != file.end());
    for (std::size_t i = 0; i < 4; ++i) found[static_cast<std::ptrdiff_t>(at + i)] = static_cast<std::uint8_t>(value >> (24 - 8 * i));
}
void set_movie_timescale(Bytes& file, std::uint32_t value) { patch(file, "mvhd", 16, value); }
void set_track_timescale(Bytes& file, std::uint32_t value) { patch(file, "mdhd", 16, value); }
void set_packet_duration(Bytes& file, std::uint32_t value) { patch(file, "stts", 16, value); }
// 0 stands for "the whole track".
[[maybe_unused]] void set_edit_duration(Bytes& file, std::uint32_t value) { patch(file, "elst", 12, value); }
// Turns the edit list into version 1, whose durations have 64 bits. The audio moves by eight bytes.
void set_wide_edit_duration(Bytes& file, std::uint64_t value) {
    for (const std::string_view box : {"moov", "trak", "edts", "elst"}) {
        const auto found = std::search(file.begin(), file.end(), box.begin(), box.end());
        CHECK(found != file.end());
        found[-1] = static_cast<std::uint8_t>(found[-1] + 8);
        if (found[-1] < 8) ++found[-2];
    }
    patch(file, "elst", 4, 1u << 24);
    const std::string_view name = "elst";
    const auto times = std::search(file.begin(), file.end(), name.begin(), name.end()) + 12;
    Bytes wide;
    put_u64(wide, value);
    put_u64(wide, 1024);
    file.insert(file.erase(times, times + 8), wide.begin(), wide.end());
}

std::string open_error(const Bytes& data) {
    TempPath temp;
    store(temp.path, data);
    return message_of([&] { open_source(temp.path); });
}

bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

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

TEST(claimed_lengths_are_limited) {
    // 48,700 packets that claim 2^32 - 1 seconds each: times 44,100 that does not fit 64 bits.
    Bytes wraps = make_m4a(100'000, 48'700);
    set_track_timescale(wraps, 1);
    set_packet_duration(wraps, 0xFFFFFFFF);
    CHECK(contains(open_error(wraps), "100 hours"));

    Bytes file = make_m4a(100'000);
    set_track_timescale(file, 1);
    set_packet_duration(file, 3600);  // 100 packets of an hour
    CHECK(contains(open_error(file), "100 hours"));
    set_packet_duration(file, 3599);
    CHECK_EQ(open_error(file), "");

    Bytes scales = make_m4a(100'000);
    set_track_timescale(scales, 0x80000000);
    CHECK(contains(open_error(scales), "track timescale"));
    set_track_timescale(scales, 0x7FFFFFFF);
    set_movie_timescale(scales, 0x80000000);
    CHECK(contains(open_error(scales), "movie timescale"));
}

TEST(edit_list_never_overflows_or_lengthens) {
    for (const std::uint32_t movie : {1u, 1000u, 0x7FFFFFFFu}) {
        for (const std::uint64_t edit : {0ull, 0x7FFFFFFFull, 0xFFFFFFFFull * 1000}) {
            Bytes data = make_m4a(100'000);
            set_track_timescale(data, 0x7FFFFFFF);
            set_movie_timescale(data, movie);
            set_wide_edit_duration(data, edit);
            TempPath temp;
            store(temp.path, data);
            CHECK_EQ(open_error(data), "");
            CHECK_EQ(open_source(temp.path).length, 102'400 - 1024);
        }
    }
}

// An output name of up to 255 bytes is allowed, so the part file's name must not need more.
TEST(long_output_names) {
    TempPath base;
    const std::string dir = base.path + "-d";
    CHECK_EQ(::mkdir(dir.c_str(), 0700), 0);
    for (const std::size_t length : {250u, 251u, 255u}) {
        // Alike up to the last letter, and open at the same time.
        const std::string one = dir + '/' + std::string(length - 1, 'a') + '1';
        const std::string two = dir + '/' + std::string(length - 1, 'a') + '2';
        {
            OutputFile first(one), second(two);
            first.write(Bytes(10, 1));
            second.write(Bytes(20, 2));
            first.commit();
            second.commit();
        }
        CHECK(slurp(one) == Bytes(10, 1));
        CHECK(slurp(two) == Bytes(20, 2));
        { OutputFile abandoned(one); }
        std::remove(one.c_str());
        std::remove(two.c_str());
    }
    CHECK(contains(message_of([&] { OutputFile(dir + '/' + std::string(256, 'a')); }), "cannot create"));
    CHECK_EQ(::rmdir(dir.c_str()), 0);  // fails if anything was left behind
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

namespace {

struct NoProgress final : ProgressSink {
    void begin(std::int64_t) override {}
    void advance(std::int64_t) override {}
};

struct Copied {
    PipelineResult result;
    OggPages ogg;
};
Copied copy_to_opus(const Bytes& webm) {
    TempPath in, out;
    store(in.path, webm);
    ConvertRequest request;
    request.input = in.path;
    request.output = out.path;
    request.container = Container::Opus;
    NoProgress progress;
    Copied copied{MediaPipeline("").convert(request, progress), {}};
    if (copied.result.code == ExitCode::Ok) copied.ogg = read_ogg(slurp(out.path));
    return copied;
}

}  // namespace

TEST(opus_copy_keeps_packets_and_trims) {
    // The cut at the end: none, within the last packet, all of it but a sample, and 45 packets long.
    for (const std::uint32_t discard_ns : {0u, 13'500'000u, 19'979'166u, 900'000'000u}) {
        const Copied copied = copy_to_opus(make_webm(120, discard_ns, false));
        CHECK_EQ(copied.result.message, "");
        CHECK_EQ(copied.ogg.problem, "");
        const auto& packets = copied.ogg.packets;
        const std::size_t kept = discard_ns == 900'000'000 ? 75 : 120;  // packets past the end are left out
        CHECK_EQ(packets.size(), 2 + kept);
        for (std::size_t i = 2; i < packets.size(); ++i) {
            CHECK(packets[i] == (Bytes{0xFC, static_cast<std::uint8_t>(i - 2), 1, 2}));
        }
        const std::string head(packets[0].begin(), packets[0].begin() + 8), tags(packets[1].begin(), packets[1].begin() + 8);
        CHECK_EQ(head + tags, "OpusHeadOpusTags");
        CHECK_EQ(packets[0].size(), 19u);
        CHECK_EQ(copied.ogg.pages.back().granule, 120 * 960 - rescale(discard_ns, 48000, 1'000'000'000));
        for (std::size_t i = 0; i + 1 < copied.ogg.pages.size(); ++i) {
            const auto& page = copied.ogg.pages[i];
            CHECK_EQ(page.granule, i < 2 ? 0 : static_cast<std::int64_t>(page.packets_ended - 2) * 960);
        }
    }
}

TEST(opus_copy_refuses_what_it_cannot_place) {
    const auto with_packet_start = [](std::uint8_t toc, std::uint8_t count) {
        Bytes file = make_webm(50, 0, false);
        const Bytes block = {0x81, 0, 0, 0, 0xFC, 7};
        const auto found = std::search(file.begin(), file.end(), block.begin(), block.end());
        found[4] = toc;
        found[5] = count;
        return copy_to_opus(file).result.message;
    };
    CHECK_EQ(with_packet_start(0xFC, 7), "");
    CHECK(contains(with_packet_start(0xFF, 0), "Opus packet"));   // no frames
    CHECK(contains(with_packet_start(0xFF, 7), "Opus packet"));   // 140 ms
    CHECK_EQ(with_packet_start(0xFF, 6), "");                     // 120 ms, the limit
    for (const auto& [size, good] : {std::pair{2 * 61'440u, true}, std::pair{2 * 61'440u + 1, false}}) {
        Bytes block(4 + size), extra = make_webm(50, 0, true);  // ends inside a cluster of unknown size
        block[0] = 0x81;
        block[4] = 0xFC;
        element(extra, 0xA3, block);
        CHECK_EQ(copy_to_opus(extra).result.message.empty(), good);
    }
    CHECK(contains(copy_to_opus(make_m4a(100'000)).result.message, "the input is AAC"));
}

#ifndef __ANDROID__  // The shell user of the Android tests may not create sockets in its directory.

namespace {

// A codec server that answers every packet with silence, so that damaged files go through the
// whole conversion and not only through the readers.
class SilentCodecs {
public:
    SilentCodecs() {
        path_ = temp_.path + ".sock";
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        path_.copy(address.sun_path, sizeof address.sun_path - 1);
        listener_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK_EQ(::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
        CHECK_EQ(::listen(listener_, 8), 0);
        thread_ = std::thread([this] {
            for (int fd; (fd = ::accept(listener_, nullptr, nullptr)) >= 0;) std::thread(serve, fd).detach();
        });
    }
    ~SilentCodecs() {
        ::shutdown(listener_, SHUT_RDWR);  // wakes accept()
        thread_.join();
        ::close(listener_);
        std::remove(path_.c_str());
    }
    const std::string& path() const { return path_; }

private:
    static void serve(int fd) {
        std::uint32_t rate = 0, channels = 0;
        bool encoder = false, format_sent = false;
        std::size_t pcm = 0;  // bytes the encoder has not yet turned into a packet
        for (Bytes head(5); ::recv(fd, head.data(), 5, MSG_WAITALL) == 5;) {
            Cursor cursor(head);
            const char type = static_cast<char>(cursor.u8());
            Bytes body(cursor.u32());
            if (!body.empty() && ::recv(fd, body.data(), body.size(), MSG_WAITALL) != static_cast<ssize_t>(body.size())) break;
            Bytes reply;
            const auto message = [&reply](std::string_view kind, ByteView payload) {
                put_text(reply, kind);
                put_u32(reply, payload.size());
                put_bytes(reply, payload);
            };
            if (type == 'D' || type == 'E') {
                Cursor open(body);
                open.skip(4);
                rate = open.u32();
                channels = open.u32();
                encoder = type == 'E';
                continue;
            }
            if (!format_sent) {
                Bytes format;
                for (const std::uint32_t value : {rate, channels, encoder ? 2048u : 0u, 2u}) put_u32(format, value);
                put_bytes(format, kAacLc44100Stereo);
                put_u16(format, 0);
                message("F", format);
                format_sent = true;
            }
            const std::size_t frame = 1024 * 2 * std::size_t{channels};
            if (type == 'P' && !encoder) message("P", Bytes(frame));
            if (encoder) pcm += type == 'P' ? body.size() : 2 * frame;
            for (; encoder && pcm >= frame; pcm -= frame) message("P", Bytes(8));
            if (type == 'Z') message("Z", {});
            if (::send(fd, reply.data(), reply.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(reply.size()) || type == 'Z') break;
        }
        ::close(fd);
    }

    TempPath temp_;
    std::string path_;
    int listener_ = -1;
    std::thread thread_;
};

// Output files over this size fail to write, as on a full phone.
class FileSizeLimit {
public:
    explicit FileSizeLimit(rlim_t bytes) {
        ::getrlimit(RLIMIT_FSIZE, &old_);
        const rlimit limit{bytes, old_.rlim_max};
        handler_ = std::signal(SIGXFSZ, SIG_IGN);
        CHECK_EQ(::setrlimit(RLIMIT_FSIZE, &limit), 0);
    }
    ~FileSizeLimit() {
        ::setrlimit(RLIMIT_FSIZE, &old_);
        std::signal(SIGXFSZ, handler_);
    }

private:
    rlimit old_{};
    void (*handler_)(int) = nullptr;
};

const std::pair<Codec, Container> kOutputs[] = {
    {Codec::PcmS16le, Container::Wav}, {Codec::Aac, Container::M4a},   {Codec::Copy, Container::M4a},
    {Codec::Copy, Container::Opus},    {Codec::Opus, Container::Opus}, {Codec::Vorbis, Container::Ogg},
    {Codec::Flac, Container::Flac}};

PipelineResult convert(const Bytes& data, std::pair<Codec, Container> to, const SilentCodecs& codecs) {
    TempPath in, out;
    store(in.path, data);
    std::remove(out.path.c_str());
    ConvertRequest request;
    request.input = in.path;
    request.output = out.path;
    request.codec = to.first;
    request.container = to.second;
    NoProgress progress;
    const PipelineResult result = MediaPipeline(codecs.path()).convert(request, progress);
    CHECK_EQ(::access(out.path.c_str(), F_OK) == 0, result.code == ExitCode::Ok);
    CHECK(::access((out.path + ".part").c_str(), F_OK) != 0);
    if (result.code == ExitCode::Ok && (to.second == Container::Opus || to.second == Container::Ogg)) {
        CHECK_EQ(read_ogg(slurp(out.path)).problem, "");
    }
    return result;
}

}  // namespace

TEST(whole_conversions_with_silent_codecs) {
    const SilentCodecs codecs;
    for (const auto& to : kOutputs) {
        if (to.second != Container::Opus || to.first != Codec::Copy) CHECK_EQ(convert(make_m4a(100'000), to, codecs).message, "");
        if (to.second != Container::M4a || to.first != Codec::Copy) CHECK_EQ(convert(make_webm(50, 0, false), to, codecs).message, "");
    }
}

// The app always asks for 128k. libvorbis refuses that for some tracks; they must still come out.
TEST(vorbis_at_bitrates_it_does_not_know) {
    for (const std::uint32_t rate : {7350u, 8000u, 22050u, 44100u, 64000u, 96000u, 192000u}) {
        for (const std::uint32_t channels : {1u, 2u}) {
            for (const std::uint32_t bitrate : {1u, 128'000u, 4'000'000'000u}) {
                TempPath temp;
                CHECK_EQ(message_of([&] {
                    OutputFile out(temp.path);
                    VorbisWriter writer(out, 1, bitrate, std::nullopt);
                    writer.begin(rate, channels);
                    writer.write(std::vector<std::int16_t>(5000 * channels));
                    writer.finish();
                    out.commit();
                }), "");
                const OggPages pages = read_ogg(slurp(temp.path));
                CHECK_EQ(pages.problem, "");
                CHECK(!pages.pages.empty() && pages.pages.back().granule == 5000);
            }
        }
    }
}

// The index of an m4a file is given room before the audio is known. A file that claims 99 hours
// but holds 100 packets must not get 62 MB of it.
TEST(claimed_length_does_not_fill_the_storage) {
    const SilentCodecs codecs;
    Bytes data = make_m4a(100'000);
    set_track_timescale(data, 1);
    set_packet_duration(data, 3564);
    set_edit_duration(data, 0);
    const FileSizeLimit limit(2 << 20);
    CHECK(contains(convert(data, {Codec::Aac, Container::M4a}, codecs).message, "decoder stopped after"));
}

// Damage that lands on sizes, durations and timescales, through to the finished file.
TEST(damaged_files_through_the_whole_conversion) {
    const SilentCodecs codecs;
    const FileSizeLimit limit(2 << 20);
    for (const Bytes& good : {make_m4a(100'000), make_webm(50, 13'500'000, false)}) {
        std::uint32_t random = 1;
        const auto next = [&random] { return random = random * 1664525u + 1013904223u, random >> 8; };
        static constexpr std::uint32_t kValues[] = {0,          1,          2,          0xFFFF,    0x4000000,
                                                    0x40000000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
        const std::size_t structure = std::min<std::size_t>(good.size(), 1700) - 4;
        for (int round = 0; round < 2100; ++round) {
            Bytes bad = good;
            if (good[4] == 'f' && round % 4 < 2) {
                set_edit_duration(bad, 0);  // no true length beside a damaged one
                (round % 4 ? set_packet_duration : set_track_timescale)(bad, kValues[next() % std::size(kValues)]);
            }
            for (int i = round % 3; i >= 0; --i) {
                const std::size_t at = next() % structure;
                const std::uint32_t value = kValues[next() % std::size(kValues)];
                if (round % 2) {
                    bad[at] ^= static_cast<std::uint8_t>(1u << next() % 8);
                } else {
                    for (std::size_t k = 0; k < 4; ++k) bad[at + k] = static_cast<std::uint8_t>(value >> (24 - 8 * k));
                }
            }
            const PipelineResult result = convert(bad, kOutputs[round % std::size(kOutputs)], codecs);
            CHECK(!contains(result.message, "cannot write"));
        }
    }
}

#endif
