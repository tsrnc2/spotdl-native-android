// audioconv: Android's decoder and AAC encoder, reached through the app.
//
// A program started by the app cannot rely on MediaCodec itself (it hangs on
// Android 7 and 17, see step 01), so the app's process runs MediaCodec in Java
// and serves it on a private Unix socket. One connection is one codec session.
//
// Every message is: type (1 byte), payload size (4 bytes), payload. Integers
// are big-endian; PCM is interleaved signed 16-bit little-endian.
//
//   to the app    'D' open decoder: u32 version, u32 rate, u32 channels, u32 largest packet,
//                     u16 length + MIME type, then three times u32 length + codec data (csd-0..2)
//                 'E' open encoder: u32 version, u32 rate, u32 channels, u32 bitrate, u16 length + MIME type
//                 'P' one packet (decoder) or PCM (encoder)
//                 'Z' end of input
//   from the app  'F' output format, once and first: u32 rate, u32 channels, u32 encoder start samples,
//                     u32 length + codec data, u16 length + codec name
//                 'P' PCM (decoder) or one packet (encoder)
//                 'Z' end of output
//                 'X' failure: UTF-8 text
#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "file.hpp"
#include "source.hpp"

namespace audioconv {

inline constexpr const char kSocketVariable[] = "AUDIOCONV_CODEC_SOCKET";
inline constexpr std::uint32_t kProtocolVersion = 1;

struct CodecFormat {
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
    std::uint32_t encoder_delay = 0;
    Bytes config;
    std::string codec_name;
};

class CodecSession {
public:
    static CodecSession decoder(const std::string& socket_path, const AudioSource& source);
    static CodecSession aac_encoder(const std::string& socket_path, std::uint32_t sample_rate, std::uint32_t channels,
                                    std::uint32_t bitrate_bps);
    ~CodecSession();
    CodecSession(CodecSession&& other) noexcept;
    CodecSession& operator=(CodecSession&&) = delete;

    // Queues input. The bytes go out while the session waits in pump() or receive().
    void queue(ByteView data);
    void queue_end();
    std::size_t queued() const { return outgoing_.size() - sent_; }

    // Sends queued input and takes in output until nothing is queued.
    void pump();
    // The next output, or nothing when the codec is done. Returns early, with
    // `needs_input` set, when more input could be sent but none is queued.
    std::optional<Bytes> receive(bool& needs_input);

    // Known once output has arrived.
    const std::optional<CodecFormat>& format() const { return format_; }

private:
    CodecSession(const std::string& socket_path, const char* name);
    void message(char type, ByteView payload);
    void step();
    void parse();

    int fd_ = -1;
    std::string name_;
    Bytes outgoing_;
    std::size_t sent_ = 0;
    bool input_ended_ = false;
    Bytes incoming_;
    std::deque<Bytes> output_;
    std::optional<CodecFormat> format_;
    bool output_ended_ = false;
};

}  // namespace audioconv
