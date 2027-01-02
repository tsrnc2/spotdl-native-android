"""Host stand-in for the app's AudioCodecServer: same protocol, FFmpeg instead of MediaCodec.

Test only. It decodes the packets audioconv sends (not the input file), so the
readers, the trims, the protocol and the writers are all exercised on the host.

AUDIOCONV_TEST_FAULT: "short" ends the decoder halfway, "error" reports a failure.
"""

import os
import socket
import struct
import subprocess
import threading


def crc_table():
    table = []
    for value in range(256):
        value <<= 24
        for _ in range(8):
            value = ((value << 1) ^ 0x04C11DB7 if value & 0x80000000 else value << 1) & 0xFFFFFFFF
        table.append(value)
    return table


CRC = crc_table()


def ogg_page(packet: bytes, flags: int, granule: int, sequence: int) -> bytes:
    lacing = bytes([255] * (len(packet) // 255) + [len(packet) % 255])
    head = struct.pack("<4sBBqIIIB", b"OggS", 0, flags, granule, 1, sequence, 0, len(lacing)) + lacing
    crc = 0
    for byte in head + packet:
        crc = (crc << 8 & 0xFFFFFFFF) ^ CRC[crc >> 24 ^ byte]
    return head[:22] + struct.pack("<I", crc) + head[26:] + packet


def adts(config: bytes, size: int) -> bytes:
    bits = int.from_bytes(config[:2], "big")
    profile, rate, channels, size = (bits >> 11) - 1, bits >> 7 & 15, bits >> 3 & 15, size + 7
    return bytes([0xFF, 0xF1, profile << 6 | rate << 2 | channels >> 2, (channels & 3) << 6 | size >> 11,
                  size >> 3 & 0xFF, (size & 7) << 5 | 0x1F, 0xFC])


def ffmpeg(arguments: list, data: bytes) -> bytes:
    command = ["ffmpeg", "-nostdin", "-v", "error", *arguments, "pipe:1"]
    return subprocess.run(command, input=data, stdout=subprocess.PIPE, check=True).stdout


class CodecServer:
    ENCODER_DELAY = 1024  # FFmpeg's AAC encoder

    def __init__(self, path: str):
        self.path = path
        self.sessions = 0
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(path)
        self.listener.listen()
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                connection, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(connection,), daemon=True).start()

    def close(self):
        self.listener.close()
        os.unlink(self.path)

    def serve(self, connection):
        self.sessions += 1
        try:
            with connection, connection.makefile("rwb") as stream:
                kind, body = self.read(stream)
                fault = os.environ.get("AUDIOCONV_TEST_FAULT")
                if fault == "error":
                    self.write(stream, b"X", b"requested by the test")
                elif kind == b"D":
                    self.decode(stream, body, fault == "short")
                else:
                    self.encode(stream, body)
        except (EOFError, ConnectionError):
            pass
        finally:
            self.sessions -= 1

    @staticmethod
    def read(stream):
        head = stream.read(5)
        if len(head) < 5:
            raise EOFError
        size = struct.unpack(">I", head[1:])[0]
        body = stream.read(size)
        if len(body) < size:
            raise EOFError
        return head[:1], body

    @staticmethod
    def write(stream, kind, body=b""):
        stream.write(kind + struct.pack(">I", len(body)) + body)
        stream.flush()

    def format(self, stream, rate, channels, delay=0, config=b""):
        name = b"ffmpeg"
        body = struct.pack(">4I", rate, channels, delay, len(config)) + config + struct.pack(">H", len(name)) + name
        self.write(stream, b"F", body)

    def decode(self, stream, body, short):
        version, rate, channels, _largest, mime_size = struct.unpack(">4IH", body[:18])
        assert version == 1
        mime, at, configs = body[18 : 18 + mime_size], 18 + mime_size, []
        for _ in range(3):
            size = struct.unpack(">I", body[at : at + 4])[0]
            configs.append(body[at + 4 : at + 4 + size])
            at += 4 + size
        assert at == len(body)
        opus = mime == b"audio/opus"
        data, count = [], 0
        if opus:
            assert struct.unpack("=Q", configs[1])[0] == round(struct.unpack("<H", configs[0][10:12])[0] * 1e9 / 48000)
            data = [ogg_page(configs[0], 2, 0, 0), ogg_page(b"OpusTags" + bytes(8), 0, 0, 1)]
        while True:
            kind, packet = self.read(stream)
            if kind == b"Z":
                break
            count += 1
            data.append(ogg_page(packet, 0, count * 960, count + 1) if opus else adts(configs[0], len(packet)) + packet)
        source = ["-c:a", "libopus", "-f", "ogg"] if opus else ["-f", "aac"]
        pcm = ffmpeg([*source, "-i", "pipe:0", "-ac", str(channels), "-f", "s16le"], b"".join(data))
        if short:
            pcm = pcm[: len(pcm) // 8 * 4]
        self.format(stream, rate, channels)
        for start in range(0, len(pcm), 7680):
            self.write(stream, b"P", pcm[start : start + 7680])
        self.write(stream, b"Z")

    def encode(self, stream, body):
        version, rate, channels, bitrate, _ = struct.unpack(">4IH", body[:18])
        assert version == 1
        pcm = []
        while True:
            kind, data = self.read(stream)
            if kind == b"Z":
                break
            pcm.append(data)
        arguments = ["-f", "s16le", "-ar", str(rate), "-ac", str(channels), "-i", "pipe:0"]
        stream_data = ffmpeg([*arguments, "-c:a", "aac", "-b:a", str(bitrate), "-f", "adts"], b"".join(pcm))
        profile, index, layout = stream_data[2] >> 6, stream_data[2] >> 2 & 15, (stream_data[2] & 1) << 2 | stream_data[3] >> 6
        self.format(stream, rate, channels, self.ENCODER_DELAY,
                    ((profile + 1) << 11 | index << 7 | layout << 3).to_bytes(2, "big"))
        at = 0
        while at < len(stream_data):
            size = (stream_data[at + 3] & 3) << 11 | stream_data[at + 4] << 3 | stream_data[at + 5] >> 5
            self.write(stream, b"P", stream_data[at + 7 : at + size])
            at += size
        self.write(stream, b"Z")
