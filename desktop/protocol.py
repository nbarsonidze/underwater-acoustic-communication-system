"""Acoustic framing and airtime for the two modem modes."""
from dataclasses import dataclass
import binascii
import secrets
import struct
import zlib

MANIFEST = struct.Struct("<BBBBBH I 5x")
IMAGE, TEXT = 1, 2
START, DATA, PARITY, INLINE, ICON = range(1, 6)
COLOR = 3
EFFECT = 4
HANGMAN = 5
HANGMAN_COMMAND = ord("H")  # ColorIcon command followed by the guess mask and word.
EFFECT_NAMES = {1: "Wave", 2: "Beacon", 3: "Check mark", 4: "Blank screen"}
COLOR_START, COLOR_DATA, COLOR_PARITY, COLOR_ICON, COLOR_INLINE = range(6, 11)
COLOR_CODED_DATA, COLOR_CODED_REPAIR = 11, 12
JPEG, PALETTE, PALETTE_DEFLATE, CIRCLE_MASKS, CIRCLE_JPEG = range(5)
COLOR_CODECS = (JPEG, PALETTE, PALETTE_DEFLATE, CIRCLE_MASKS, CIRCLE_JPEG)
RX_CIRCLE_VERSION = 6
RX_PHOTO_VERSION = 8
TX_FAST_VERSION = 4
COLOR_LIMIT = 48 * 1024
BLOCK = 96
COLOR_CHUNK = BLOCK - 3
COLOR_STRIPE = 24
COLOR_MAX_REPAIR = 6
PREAMBLE = (0, 3, 1, 2, 0, 1, 3, 2, 3, 0, 2, 1, 1, 3, 0, 2)

PRESETS = ("4-PPM 250", "4-PPM 125", "v2.6 Range", "4-PPM 500", "4-PPM 625", "4-PPM 800")
FAST_MODE = PRESETS[3]


@dataclass(frozen=True)
class Preset:
    name: str
    mode: str
    short_copies: int = 2
    data_copies: int = 1
    repair: bool = True
    gap_ms: int = 0

    def __post_init__(self):
        if not self.name.strip() or len(self.name) > 32:
            raise ValueError("Use a preset name of 1–32 characters.")
        if self.mode not in PRESETS:
            raise ValueError("Choose a supported modem mode.")
        if not 1 <= self.short_copies <= 5 or not 1 <= self.data_copies <= 3:
            raise ValueError("Use 1–5 short sends and 1–3 data copies.")
        if not 0 <= self.gap_ms <= 5000:
            raise ValueError("Use an extra gap of 0–5,000 ms.")

    @property
    def extra_gap(self):
        return self.gap_ms / 1000

    def schedule(self, frames):
        if frames[0].kind in (INLINE, ICON, COLOR_ICON, COLOR_INLINE):
            return [frames[0]] * self.short_copies
        return [
            frame for frame in frames if frame.kind not in (PARITY, COLOR_PARITY, COLOR_CODED_REPAIR) or self.repair
            for _ in range(self.data_copies if frame.kind in (DATA, COLOR_DATA, COLOR_CODED_DATA) else 1)
        ]


DEFAULT_PRESETS = {mode: Preset(mode, mode) for mode in PRESETS}

EXP = [1] * 512
LOG = [0] * 256
for i in range(1, 255):
    v = EXP[i-1] << 1
    EXP[i] = v ^ 0x11D if v & 256 else v
    LOG[EXP[i]] = i
for i in range(255, len(EXP)):
    EXP[i] = EXP[i-255]


def mul(a, b):
    return EXP[LOG[a]+LOG[b]] if a and b else 0


def generator():
    coeff = [1]
    for root in EXP[:8]:
        coeff = [a ^ mul(b, root) for a, b in zip(coeff+[0], [0]+coeff)]
    return coeff


GEN = generator()


def rs_encode(raw):
    work = bytearray(raw) + bytearray(8)
    for i in range(len(raw)):
        value = work[i]
        if value:
            for j in range(1, 9):
                work[i+j] ^= mul(GEN[j], value)
    return raw + work[-8:]


def crc16(raw):
    return binascii.crc_hqx(raw, 0xffff)


def crc8(raw):
    crc = 0
    for byte in raw:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ (7 if crc & 128 else 0)) & 255
    return crc


def hamming(n):
    a, b, c, d = [(n >> i) & 1 for i in (3, 2, 1, 0)]
    word = ((a ^ b ^ d) << 7) | ((a ^ c ^ d) << 6) | (a << 5)
    word |= ((b ^ c ^ d) << 4) | (b << 3) | (c << 2) | (d << 1)
    return word | (word.bit_count() & 1)


def protect(header):
    wire = bytearray()
    for i in range(0, len(header), 4):
        words = [hamming(n) for b in header[i:i+4] for n in (b >> 4, b & 15)]
        wire.extend(sum(((w >> k) & 1) << (7-j) for j, w in enumerate(words))
                    for k in range(7, -1, -1))
    return bytes(wire)


@dataclass(frozen=True)
class Frame:
    kind: int
    index: int
    payload: bytes

    def wire(self, job):
        hdr = struct.pack("<BIBB", 0x30 | self.kind, job, self.index, len(self.payload))
        return protect(hdr + bytes([crc8(hdr)])) + rs_encode(
            self.payload + crc16(hdr + self.payload).to_bytes(2, "big"))


def bitmap_crc(width, height, pixels):
    return zlib.crc32(bytes((width, height)) + pixels)


def color_crc(width, height, codec, encoded):
    return zlib.crc32(encoded, zlib.crc32(bytes((COLOR, width, height, codec))))


def color_manifest(width, height, codec, encoded):
    if (width != height or not 1 <= width <= 240 or
            codec not in COLOR_CODECS or not 1 <= len(encoded) <= COLOR_LIMIT):
        raise ValueError("Invalid color image dimensions, codec or size")
    return MANIFEST.pack(COLOR, width, height, 0, codec, len(encoded),
                         color_crc(width, height, codec, encoded))


def color_frames(width, height, codec, encoded, *, range_mode=False):
    meta = color_manifest(width, height, codec, encoded)
    if len(meta) + len(encoded) <= (RANGE_PAYLOAD if range_mode else BLOCK):
        return [Frame(COLOR_INLINE, 0, meta + encoded)]

    size = RANGE_BLOCK if range_mode else BLOCK
    block_size = size - 3
    blocks = [encoded[i:i+block_size] for i in range(0, len(encoded), block_size)]

    def chunk(kind, index, data):
        return Frame(kind, index & 255, struct.pack("<BH", index >> 8, len(encoded)) + data)

    start = Frame(COLOR_START, 0, meta)
    frames = [start]
    for first in range(0, len(blocks), 4):
        group = blocks[first:first+4]
        parity = bytearray(len(group[0]))
        for index, data in enumerate(group, first):
            frames.append(chunk(COLOR_DATA, index, data))
            for offset, byte in enumerate(data):
                parity[offset] ^= byte
        frames.append(chunk(COLOR_PARITY, first//4, parity))
    return [*frames, start]


def coded_photo_chunks(length):
    return (length + MANIFEST.size + COLOR_CHUNK - 1) // COLOR_CHUNK


def coded_photo_repair_count(chunk_count):
    return max(2, (chunk_count + 3) // 4)


def photo_chunk_index(frame):
    return frame.index | (frame.payload[0] << 8)


def coded_color_frames(width, height, codec, encoded):
    """Protect the manifest and image together with systematic RS erasure coding."""
    blob = color_manifest(width, height, codec, encoded) + encoded
    blocks = [blob[i:i+COLOR_CHUNK] for i in range(0, len(blob), COLOR_CHUNK)]

    def frame(kind, index, data):
        return Frame(kind, index & 255, struct.pack("<BH", index >> 8, len(encoded)) + data)

    stripes = []
    for first in range(0, len(blocks), COLOR_STRIPE):
        data = blocks[first:first+COLOR_STRIPE]
        stripe = [frame(COLOR_CODED_DATA, first+i, block) for i, block in enumerate(data)]
        for row in range(coded_photo_repair_count(len(data))):
            # A Cauchy matrix supplies independent repair equations for any missing subset.
            parity = 0
            for i, block in enumerate(data):
                coefficient = EXP[255-LOG[i ^ (COLOR_STRIPE+row)]]
                parity ^= int.from_bytes(block.translate(COLOR_MULTIPLES[coefficient]), "little")
            index = first // COLOR_STRIPE * COLOR_MAX_REPAIR + row
            stripe.append(frame(COLOR_CODED_REPAIR, index, parity.to_bytes(len(data[0]), "little")))
        stripes.append(stripe)

    # Spread neighboring losses across different stripes in larger photos.
    return [stripe[i] for i in range(max(map(len, stripes))) for stripe in stripes if i < len(stripe)]


COLOR_MULTIPLES = tuple(bytes(mul(a, b) for b in range(256)) for a in range(256))


def new_id():
    return secrets.randbelow(0xffffffff) + 1


def frames(canonical, width, height, view, codec, encoded, *, kind=IMAGE, cached=False):
    if cached:
        ref = Frame(ICON, 0, struct.pack("<BBI", 1, view, bitmap_crc(width, height, canonical)))
        return [ref, ref]
    if len(canonical) > 2048 or not 1 <= len(encoded) <= 2048:
        raise ValueError("Payload must contain 1–2048 encoded bytes")
    crc = bitmap_crc(width, height, canonical) if kind == IMAGE else zlib.crc32(canonical)
    meta = MANIFEST.pack(kind, width, height, view, codec, len(encoded), crc)
    if len(meta) + len(encoded) <= BLOCK:
        inline = Frame(INLINE, 0, meta + encoded)
        return [inline, inline]
    start = Frame(START, 0, meta)
    blocks = [encoded[i:i+BLOCK] for i in range(0, len(encoded), BLOCK)]
    repair = []
    for i in range(0, len(blocks), 4):
        group = blocks[i:i+4]
        check = bytearray(len(group[0]))
        for chunk in group:
            for j, b in enumerate(chunk):
                check[j] ^= b
        repair.append(Frame(PARITY, i//4, bytes(check)))
    return [start, *(Frame(DATA, i, b) for i, b in enumerate(blocks)), *repair, start]


RANGE_PAYLOAD = 26
RANGE_BLOCK = 20


def range_frames(canonical, width, height, view, codec, encoded, *, kind=IMAGE, cached=False):
    if cached:
        ref = Frame(ICON, 0, struct.pack("<BBI", 1, view, bitmap_crc(width, height, canonical)))
        return [ref, ref]
    crc = bitmap_crc(width, height, canonical) if kind == IMAGE else zlib.crc32(canonical)
    meta = MANIFEST.pack(kind, width, height, view, codec, len(encoded), crc)
    if len(meta) + len(encoded) <= RANGE_PAYLOAD:
        inline = Frame(INLINE, 0, meta + encoded)
        return [inline, inline]
    start = Frame(START, 0, meta)
    blocks = [encoded[i:i+RANGE_BLOCK] for i in range(0, len(encoded), RANGE_BLOCK)]
    repairs = []
    for i in range(0, len(blocks), 4):
        group = blocks[i:i+4]
        check = bytearray(len(group[0]))
        for part in group:
            for j, b in enumerate(part):
                check[j] ^= b
        repairs.append(Frame(PARITY, i//4, bytes(check)))
    return [start, *(Frame(DATA, i, b) for i,b in enumerate(blocks)), *repairs, start]


def range_wire(frame, job):
    return struct.pack("<BIB", 0xf5 + frame.kind - 1, job, frame.index) + frame.payload


def duration(frame, preset):
    mode = preset.mode if isinstance(preset, Preset) else preset
    return payload_seconds(len(frame.payload), mode)


def payload_seconds(size, mode):
    if mode == PRESETS[2]:
        length = size + 6
        return 3*(.162 + .064*(64 + 64*((length+5)//4))) + 1.5
    symbol = {PRESETS[0]: .008, PRESETS[1]: .016, FAST_MODE: .004,
              PRESETS[4]: .0032, PRESETS[5]: .0025}[mode]
    return .032 + symbol*(len(PREAMBLE) + 4*(26+size))


def total_seconds(plan, preset):
    gap = preset.extra_gap if isinstance(preset, Preset) else 0
    return sum(duration(frame, preset) for frame in plan) + max(0, len(plan) - 1) * gap


def coded_photo_seconds(length, preset):
    chunks = coded_photo_chunks(length)
    stripes, last_stripe = divmod(chunks, COLOR_STRIPE)
    repairs = stripes * COLOR_MAX_REPAIR + (coded_photo_repair_count(last_stripe) if last_stripe else 0)
    short_repairs = coded_photo_repair_count(1) if last_stripe==1 and preset.repair else 0
    last_size = (length + MANIFEST.size - 1) % COLOR_CHUNK + 1
    full = (chunks - 1) * preset.data_copies + (repairs if preset.repair else 0) - short_repairs
    tail = preset.data_copies + short_repairs
    return (full * payload_seconds(BLOCK, preset.mode) +
            tail * payload_seconds(last_size+3, preset.mode) +
            (full + tail - 1) * preset.extra_gap)


def airtime_size(plan, preset):
    mode = preset.mode if isinstance(preset, Preset) else preset
    if mode == PRESETS[2]:
        return sum(3*(8 + 8*((len(frame.payload)+11)//4)) for frame in plan)
    return sum(26+len(frame.payload) for frame in plan)

