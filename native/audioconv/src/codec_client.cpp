#include "codec_client.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace audioconv {
namespace {

constexpr std::size_t kMaxMessage = 16u << 20;
constexpr std::size_t kCompactAt = 256 * 1024;
constexpr int kTimeoutMs = 60'000;

void put_block(Bytes& out, ByteView data) {
    put_u32(out, data.size());
    put_bytes(out, data);
}

void put_string(Bytes& out, std::string_view text) {
    put_u16(out, text.size());
    put_text(out, text);
}

// MediaCodec takes Opus delays as 64-bit nanosecond counts in the device's byte order.
Bytes native_u64(std::uint64_t value) {
    Bytes out(sizeof value);
    std::memcpy(out.data(), &value, sizeof value);
    return out;
}

}  // namespace

CodecSession::CodecSession(const std::string& socket_path, const char* name) : name_(name) {
    if (socket_path.empty()) {
        throw ConvertError(std::string("this conversion needs the app's audio codecs, but ") + kSocketVariable +
                               " is not set",
                           ExitCode::NotAvailable);
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socket_path.size() >= sizeof address.sun_path) {
        throw ConvertError(std::string(kSocketVariable) + " is too long", ExitCode::NotAvailable);
    }
    std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);

    fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) throw ConvertError(std::string("cannot create a socket: ") + std::strerror(errno));
    std::string why;
    if (::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        why = std::strerror(errno);
    } else {
        ucred peer{};
        socklen_t size = sizeof peer;
        if (::getsockopt(fd_, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != ::getuid()) {
            why = "it belongs to another app";
        }
    }
    if (!why.empty()) {
        ::close(fd_);
        throw ConvertError("cannot reach the app's audio codecs: " + why, ExitCode::NotAvailable);
    }
}

CodecSession::CodecSession(CodecSession&& other) noexcept
    : fd_(other.fd_),
      name_(std::move(other.name_)),
      outgoing_(std::move(other.outgoing_)),
      sent_(other.sent_),
      input_ended_(other.input_ended_),
      incoming_(std::move(other.incoming_)),
      output_(std::move(other.output_)),
      format_(std::move(other.format_)),
      output_ended_(other.output_ended_) {
    other.fd_ = -1;
}

CodecSession::~CodecSession() {
    if (fd_ >= 0) ::close(fd_);
}

CodecSession CodecSession::decoder(const std::string& socket_path, const AudioSource& source) {
    CodecSession session(socket_path, "decoder");
    Bytes open;
    put_u32(open, kProtocolVersion);
    put_u32(open, source.sample_rate);
    put_u32(open, source.channels);
    put_u32(open, source.largest_packet());
    const bool opus = source.codec == SourceCodec::Opus;
    put_string(open, opus ? "audio/opus" : "audio/mp4a-latm");
    put_block(open, source.config);
    if (opus) {
        // The decoder itself drops the start samples this names.
        put_block(open, native_u64(static_cast<std::uint64_t>(rescale(source.start_skip, 1'000'000'000, 48000))));
        put_block(open, native_u64(source.seek_preroll_ns));
    } else {
        put_block(open, {});
        put_block(open, {});
    }
    session.message('D', open);
    return session;
}

CodecSession CodecSession::aac_encoder(const std::string& socket_path, std::uint32_t sample_rate,
                                       std::uint32_t channels, std::uint32_t bitrate_bps) {
    CodecSession session(socket_path, "AAC encoder");
    Bytes open;
    put_u32(open, kProtocolVersion);
    put_u32(open, sample_rate);
    put_u32(open, channels);
    put_u32(open, bitrate_bps);
    put_string(open, "audio/mp4a-latm");
    session.message('E', open);
    return session;
}

void CodecSession::message(char type, ByteView payload) {
    if (payload.size() > kMaxMessage) throw ConvertError("the input file is damaged: packet too large");
    if (sent_ == outgoing_.size() || sent_ >= kCompactAt) {
        outgoing_.erase(outgoing_.begin(), outgoing_.begin() + static_cast<std::ptrdiff_t>(sent_));
        sent_ = 0;
    }
    put_u8(outgoing_, static_cast<std::uint8_t>(type));
    put_block(outgoing_, payload);
}

void CodecSession::queue(ByteView data) { message('P', data); }

void CodecSession::queue_end() {
    if (input_ended_) return;
    input_ended_ = true;
    message('Z', {});
}

// One round of poll(): sends what fits, reads what is there.
void CodecSession::step() {
    const bool sending = queued() > 0 && !output_ended_;
    pollfd poller{fd_, static_cast<short>(POLLIN | (sending ? POLLOUT : 0)), 0};
    int ready;
    do {
        ready = ::poll(&poller, 1, kTimeoutMs);
    } while (ready < 0 && errno == EINTR);
    if (ready < 0) throw ConvertError(std::string("poll failed: ") + std::strerror(errno));
    if (ready == 0) throw ConvertError("the app's " + name_ + " stopped answering");

    if (poller.revents & (POLLIN | POLLHUP | POLLERR)) {
        std::uint8_t buffer[64 * 1024];
        const ssize_t n = ::recv(fd_, buffer, sizeof buffer, MSG_DONTWAIT);
        if (n > 0) {
            put_bytes(incoming_, ByteView(buffer, static_cast<std::size_t>(n)));
            parse();
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            throw ConvertError("the app closed the connection to its " + name_);
        }
    }
    if (sending && !output_ended_ && (poller.revents & POLLOUT)) {
        const ssize_t n = ::send(fd_, outgoing_.data() + sent_, queued(), MSG_DONTWAIT | MSG_NOSIGNAL);
        // A failed send is reported by the next read, which may carry the app's reason.
        if (n > 0) sent_ += static_cast<std::size_t>(n);
    }
}

void CodecSession::parse() {
    std::size_t at = 0;
    while (incoming_.size() - at >= 5) {
        Cursor header(ByteView(incoming_).subspan(at, 5));
        const char type = static_cast<char>(header.u8());
        const std::size_t size = header.u32();
        if (size > kMaxMessage) throw ConvertError("the app's " + name_ + " sent an oversized message");
        if (incoming_.size() - at - 5 < size) break;
        const ByteView payload = ByteView(incoming_).subspan(at + 5, size);
        at += 5 + size;
        if (output_ended_) throw ConvertError("the app's " + name_ + " sent data after its end");
        switch (type) {
            case 'F': {
                if (format_) throw ConvertError("the app's " + name_ + " changed its output format");
                Cursor cursor(payload);
                CodecFormat format;
                format.sample_rate = cursor.u32();
                format.channels = cursor.u32();
                format.encoder_delay = cursor.u32();
                const ByteView config = cursor.take(cursor.u32());
                format.config.assign(config.begin(), config.end());
                const ByteView name = cursor.take(cursor.u16());
                format.codec_name.assign(name.begin(), name.end());
                if (format.sample_rate == 0 || format.sample_rate > 192'000 || format.channels == 0) {
                    throw ConvertError("the app's " + name_ + " reported an impossible format");
                }
                format_ = std::move(format);
                break;
            }
            case 'P':
                if (!format_) throw ConvertError("the app's " + name_ + " sent data before its format");
                output_.emplace_back(payload.begin(), payload.end());
                break;
            case 'Z': output_ended_ = true; break;
            case 'X':
                throw ConvertError("the app's " + name_ + " failed: " + std::string(payload.begin(), payload.end()));
            default: throw ConvertError("the app's " + name_ + " sent an unknown message");
        }
    }
    incoming_.erase(incoming_.begin(), incoming_.begin() + static_cast<std::ptrdiff_t>(at));
}

void CodecSession::pump() {
    while (queued() > 0 && !output_ended_) step();
}

std::optional<Bytes> CodecSession::receive(bool& needs_input) {
    needs_input = false;
    while (output_.empty()) {
        if (output_ended_) return std::nullopt;
        if (queued() == 0 && !input_ended_) {
            needs_input = true;
            return std::nullopt;
        }
        step();
    }
    Bytes data = std::move(output_.front());
    output_.pop_front();
    return data;
}

}  // namespace audioconv
