"""Checks the pages of an Ogg Opus or Ogg Vorbis file: checksums, order, and the position on every page.

usage: ogg_check.py FILE...   Test only. Uses no other program and nothing of audioconv.
"""

import struct
import sys
from pathlib import Path


def crc_table():
    table = []
    for value in range(256):
        value <<= 24
        for _ in range(8):
            value = (value << 1 ^ 0x04C11DB7 if value & 0x80000000 else value << 1) & 0xFFFFFFFF
        table.append(value)
    return table


CRC = crc_table()


def crc(data: bytes) -> int:
    value = 0
    for byte in data:
        value = (value << 8 & 0xFFFFFFFF) ^ CRC[value >> 24 ^ byte]
    return value


def opus_samples(packet: bytes) -> int:
    """Samples at 48 kHz in a packet (RFC 6716, section 3.1)."""
    mode = packet[0] >> 3
    frame = [480, 960, 1920, 2880][mode & 3] if mode < 12 else [480, 960][mode & 1] if mode < 16 else 120 << (mode & 3)
    return frame * [1, 2, 2, packet[1] & 63 if len(packet) > 1 else 0][packet[0] & 3]


def vorbis_block_sizes(identification: bytes, setup: bytes) -> list:
    """Block size of every mode. The modes are the last thing in the setup header, so they are read from its end."""
    short, long = 1 << (identification[28] & 15), 1 << (identification[28] >> 4)
    bits = "".join(f"{byte:08b}"[::-1] for byte in setup).rstrip("0")[:-1]  # without padding and framing bit
    sizes, found = [], []
    for count in range(1, 65):  # a mode: long block?, window type 0, transform type 0, mapping
        mode = bits[len(bits) - 41 * count :][:41]
        if "1" in mode[1:33] or "1" in mode[39:]:
            break
        sizes.insert(0, long if mode[0] == "1" else short)
        if int(bits[len(bits) - 41 * count - 6 :][:6][::-1], 2) == count - 1:
            found = list(sizes)
    return found


def vorbis_samples(packets: list) -> list:
    """Samples that each audio packet completes (Vorbis I, section 1.3.2)."""
    sizes = vorbis_block_sizes(packets[0], packets[2])
    mode_bits = (len(sizes) - 1).bit_length()
    blocks = [sizes[packet[0] >> 1 & (1 << mode_bits) - 1] for packet in packets[3:]]
    return [0] + [before // 4 + block // 4 for before, block in zip(blocks, blocks[1:])]


def check(path: Path, length: int = None) -> list:
    """Returns what is wrong with the file; an empty list if nothing is. `length`: the samples it has to hold."""
    data, at, problems = path.read_bytes(), 0, []
    pages, packets, partial, serial = [], [], None, None  # pages: position, packets ended so far
    while at < len(data):
        if data[at : at + 5] != b"OggS\0" or len(data) - at < 27:
            return [*problems, f"no page at byte {at}"]
        flags, granule, page_serial, sequence, checksum, count = struct.unpack("<BqIIIB", data[at + 5 : at + 27])
        lacing = data[at + 27 : at + 27 + count]
        end = at + 27 + count + sum(lacing)
        number = len(pages)
        if len(lacing) != count or end > len(data):
            return [*problems, f"page {number} is cut short"]
        if crc(data[at : at + 22] + bytes(4) + data[at + 26 : end]) != checksum:
            problems.append(f"page {number}: checksum")
        serial = page_serial if serial is None else serial
        if (page_serial, sequence) != (serial, number):
            problems.append(f"page {number}: number {sequence} of stream {page_serial:#x}")
        if bool(flags & 2) != (number == 0) or bool(flags & 4) != (end == len(data)):
            problems.append(f"page {number}: first or last page flag")
        if bool(flags & 1) != (partial is not None):
            problems.append(f"page {number}: continuation flag")
        body, ended = at + 27 + count, 0
        for size in lacing:
            partial = (partial or b"") + data[body : body + size]
            body += size
            if size < 255:
                packets.append(partial)
                partial, ended = None, ended + 1
        if (granule == -1) != (ended == 0):
            problems.append(f"page {number}: position {granule} with {ended} packets ended")
        pages.append((granule, len(packets)))
        at = end
    if partial is not None:
        problems.append("the last packet does not end")

    opus = packets[0].startswith(b"OpusHead")
    headers = 2 if opus else 3
    if not opus and not packets[0].startswith(b"\x01vorbis"):
        return [*problems, "neither Opus nor Vorbis"]
    if pages[0] != (0, 1) or (0, headers) not in pages:
        problems.append("headers do not have their own pages")
    samples = [0] * headers + ([opus_samples(packet) for packet in packets[2:]] if opus else vorbis_samples(packets))
    skip = struct.unpack("<H", packets[0][10:12])[0] if opus else 0
    audio = [page for page in pages if page[1] > headers and page[0] != -1]
    previous = 0
    for number, (granule, ended) in enumerate(audio):
        total, last = sum(samples[:ended]), number + 1 == len(audio)
        if (granule > total or granule <= previous) if last else granule != total:
            problems.append(f"audio page {number}: position {granule}, but its packets end at {total}")
        previous = granule
    if audio[-1][0] <= skip or audio[-1][0] <= sum(samples[:-1]):
        problems.append("the end cuts off whole packets")
    if length is not None and audio[-1][0] - skip != length:
        problems.append(f"{audio[-1][0] - skip} samples instead of {length}")
    return problems


if __name__ == "__main__":
    failed = False
    for name in sys.argv[1:]:
        found = check(Path(name))
        failed |= bool(found)
        print(f"{name}: {'; '.join(found[:5]) or 'ok'}")
    sys.exit(failed)
