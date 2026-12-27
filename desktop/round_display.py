"""Prepare and preview the bytes sent to the GC9A01 receiver."""
from dataclasses import dataclass
from collections import Counter
from functools import lru_cache
from io import BytesIO
from math import isqrt
from pathlib import Path
import struct
import zlib

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageOps, ImageStat, TiffImagePlugin

import pictures
import protocol

SIZE = 240
QUICK = "Quick"
FULL = "Full resolution"
QUALITIES = {"Smaller file": 35, "Balanced": 65, "More detail": 85}
QUICK_AIRTIME = 55
TEXT_COLUMNS, TEXT_ROWS = 12, 8
QUICK_SIZES = (240, 192, 160, 144, 128, 112, 104, 96, 88, 80, 72, 64, 56, 48, 40, 32, 24)
QUICK_QUALITIES = (92, 85, 75, 65, 55, 45, 38, 32, 27, 23, 20, 17, 14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
TILE = 16
MASK_HEADER = struct.Struct("<BBBBH")
MASK_ERROR = {"Smaller file": 1000, "Balanced": 480, "More detail": 150}


@lru_cache(maxsize=32)
def circle_rows(side):
    rows = []
    for y in range(side):
        radius = isqrt(side**2 - (2*y + 1 - side)**2)
        rows.append(((side - radius)//2, (side + radius + 1)//2))
    return tuple(rows)


def circle_mask(side):
    mask = Image.new("L", (side, side))
    for y, (left, right) in enumerate(circle_rows(side)):
        mask.paste(255, (left, y, right, y+1))
    return mask


SCREEN_MASK = circle_mask(SIZE)
DETAIL_MASK = Image.new("L", (SIZE, SIZE))
ImageDraw.Draw(DETAIL_MASK).ellipse((4, 4, SIZE - 5, SIZE - 5), fill=255)


@dataclass(frozen=True)
class ColorPicture:
    image: Image.Image
    codec: int
    encoded: bytes

    @property
    def canonical(self):
        return self.encoded


def rgb565(red, green, blue):
    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)


def rgb888(color):
    red, green, blue = color >> 11, (color >> 5) & 63, color & 31
    return ((red << 3) | (red >> 2), (green << 2) | (green >> 4), (blue << 3) | (blue >> 2))


def decode(width, height, codec, encoded):
    if codec == protocol.CIRCLE_MASKS:
        return decode_masks(width, encoded)
    if codec == protocol.CIRCLE_JPEG:
        return decode_tiles(width, encoded)
    if codec == protocol.JPEG:
        with Image.open(BytesIO(encoded)) as jpeg:
            if jpeg.size != (width, height):
                raise ValueError("JPEG dimensions differ from the transfer")
            image = jpeg.convert("RGB")
        return image.point(RGB565_CHANNELS)
    colors = [rgb888(color) for color in struct.unpack("<16H", encoded[:32])]
    packed = encoded[32:]
    if codec == protocol.PALETTE_DEFLATE:
        packed = zlib.decompress(packed, wbits=-15)
    if len(packed) != (width * height + 1) // 2:
        raise ValueError("Invalid color palette length")
    pixels = [colors[index] for byte in packed for index in (byte >> 4, byte & 15)]
    image = Image.new("RGB", (width, height))
    image.putdata(pixels[:width * height])
    return image


def jpeg(source, quality):
    output = BytesIO()
    source.save(output, "JPEG", quality=quality, subsampling=2, optimize=True, progressive=False)
    return output.getvalue()


def extend_edges(image):
    side = image.width
    extended = image.copy()
    for y, (left, right) in enumerate(circle_rows(side)):
        if left:
            extended.paste(image.getpixel((left, y)), (0, y, left, y+1))
        if right < side:
            extended.paste(image.getpixel((right-1, y)), (right, y, side, y+1))
    return extended


@lru_cache(maxsize=32)
def tiles(side):
    rows = circle_rows(side)
    return tuple((x, y) for y in range(0, side, TILE) for x in range(0, side, TILE)
                 if any(x < right and x+TILE > left for left, right in rows[y:y+TILE]))


def tile_atlas(image):
    side = image.width
    positions = tiles(side)
    columns = (side + TILE - 1)//TILE
    atlas = Image.new("RGB", (columns*TILE, ((len(positions)+columns-1)//columns)*TILE))
    extended = extend_edges(image)
    for i, (x, y) in enumerate(positions):
        tile = extended.crop((x, y, min(x+TILE, side), min(y+TILE, side)))
        atlas.paste(tile, (i%columns*TILE, i//columns*TILE))
    return atlas


def decode_tiles(side, encoded):
    positions = tiles(side)
    columns = (side + TILE - 1)//TILE
    with Image.open(BytesIO(encoded)) as jpeg_image:
        expected = (columns*TILE, ((len(positions)+columns-1)//columns)*TILE)
        if jpeg_image.size != expected:
            raise ValueError("Invalid circular JPEG dimensions")
        atlas = jpeg_image.convert("RGB").point(RGB565_CHANNELS)
    image = Image.new("RGB", (side, side))
    for i, (x, y) in enumerate(positions):
        left, top = i%columns*TILE, i//columns*TILE
        image.paste(atlas.crop((left, top, left+TILE, top+TILE)), (x, y))
    return image


def read_group4(width, height, encoded):
    directory = TiffImagePlugin.ImageFileDirectory_v2()
    for tag, value in ((256, width), (257, height), (258, 1), (259, 4), (262, 1),
                       (273, (0,)), (278, height), (279, (len(encoded),))):
        directory[tag] = value
    output = BytesIO()
    output.write(b"II*\0\x08\0\0\0")
    directory.save(output)
    output.write(encoded)
    output.seek(0)
    with Image.open(output) as image:
        return image.copy()


def decode_masks(side, encoded):
    if not encoded or not 1 <= encoded[0] <= 4 or len(encoded) < 1 + 2*encoded[0]:
        raise ValueError("Invalid circular palette")
    colors = [rgb888(color) for color in struct.unpack_from(f"<{encoded[0]}H", encoded, 1)]
    offset = 1 + 2*len(colors)
    image = Image.new("RGB", (side, side), colors[0])
    for color in colors[1:]:
        if offset+MASK_HEADER.size > len(encoded):
            raise ValueError("Incomplete circular mask")
        x, y, w, h, length = MASK_HEADER.unpack_from(encoded, offset)
        offset += MASK_HEADER.size
        if not w or not h or x+w > side or y+h > side or not 0 < length <= len(encoded)-offset:
            raise ValueError("Invalid circular mask")
        image.paste(color, (x, y, x+w, y+h), read_group4(w, h, encoded[offset:offset+length]))
        offset += length
    if offset != len(encoded):
        raise ValueError("Unexpected bytes after circular masks")
    return image


def palette_distance(a, b):
    return (a[0]-b[0])**2 + 4*((a[1]-b[1])**2 + (a[2]-b[2])**2)


def mask_candidates(image):
    side = image.width
    counts = Counter()
    for y, (left, right) in enumerate(circle_rows(side)):
        counts.update(image.crop((left, y, right, y+1)).get_flattened_data())
    colors = counts.keys()
    swatches = Image.new("RGB", (len(colors), 1))
    swatches.putdata(list(colors))
    channels = dict(zip(colors, swatches.convert("YCbCr").get_flattened_data()))
    palette = []
    for color, _ in counts.most_common():
        if all(palette_distance(channels[color], channels[other]) >= 48**2 for other in palette):
            palette.append(color)
        if len(palette) == 4:
            break

    # Each additional color is worthwhile only if it survives the preview comparison.
    for count in range(1 if len(palette) == 1 else 2, len(palette)+1):
        selected = palette[:count]
        nearest = {color: min(range(count), key=lambda i:
                   palette_distance(values, channels[selected[i]]))
                   for color, values in channels.items()}
        index = Image.new("L", image.size)
        index.putdata([nearest.get(color, 0) for color in image.get_flattened_data()])
        index = Image.composite(index, Image.new("L", image.size), circle_mask(side))
        data = bytearray(struct.pack(f"<B{count}H", count, *(rgb565(*c) for c in selected)))
        for i in range(1, count):
            plane = index.point([255 if entry == i else 0 for entry in range(256)], "1")
            bounds = plane.getbbox()
            if bounds is None:
                break
            x, y, right, bottom = bounds
            compressed = pictures.strip(plane.crop(bounds), "group4")
            if not compressed:
                break
            data.extend(MASK_HEADER.pack(x, y, right-x, bottom-y, len(compressed)))
            data.extend(compressed)
        else:
            yield bytes(data)


def palette(source):
    colors = {}
    indices = bytearray()
    for pixel in source.get_flattened_data():
        color = rgb565(*pixel)
        if color not in colors:
            if len(colors) == 16:
                return None
            colors[color] = len(colors)
        indices.append(colors[color])
    if len(indices) % 2:
        indices.append(0)
    packed = bytes((indices[i] << 4) | indices[i+1] for i in range(0, len(indices), 2))
    header = struct.pack("<16H", *colors, *([0] * (16 - len(colors))))
    compressed = zlib.compress(packed, level=9, wbits=-15)
    if len(compressed) < len(packed):
        return protocol.PALETTE_DEFLATE, header + compressed
    return protocol.PALETTE, header + packed


def exact_circle_palette(image):
    colors = image.getcolors(16)
    if not colors:
        return None
    background = max(colors)[1]
    clipped = Image.composite(image, Image.new("RGB", image.size, background), circle_mask(image.width))
    return palette(clipped)


RGB565_CHANNELS = [
    rgb888(rgb565(value, value, value))[channel]
    for channel in range(3) for value in range(256)
]


def lcd_pixels(image):
    if image.size == (SIZE, SIZE):
        return image
    source = image.load()
    cols = [col * image.width // SIZE for col in range(SIZE)]
    rows = [row * image.height // SIZE for row in range(SIZE)]
    rendered = Image.new("RGB", (SIZE, SIZE))
    rendered.putdata([source[x, y] for y in rows for x in cols])
    return rendered


def luma_edges(image):
    return image.getchannel("Y").filter(ImageFilter.FIND_EDGES)


def display_error(reference, reference_edges, image):
    visible = lcd_pixels(image).convert("YCbCr")
    delta = ImageChops.difference(reference, visible)
    luma, blue, red = ImageStat.Stat(delta, DETAIL_MASK).rms
    edge_delta = ImageChops.difference(reference_edges, luma_edges(visible))
    edge = ImageStat.Stat(edge_delta, DETAIL_MASK).rms[0]
    return luma**2 + 0.5 * (blue**2 + red**2) + 0.35 * edge**2


def quick_picture(target, resampling, preset, circle, coded):
    reference = target.convert("YCbCr")
    reference_edges = luma_edges(reference)
    candidates = []
    times = {}

    def airtime(size, codec, data):
        length = len(data)
        if length > protocol.COLOR_LIMIT:
            return float("inf")
        if length not in times:
            if coded:
                times[length] = protocol.coded_photo_seconds(length, preset)
            else:
                frames = protocol.color_frames(size, size, codec, data, range_mode=preset.mode == protocol.PRESETS[2])
                times[length] = protocol.total_seconds(preset.schedule(frames), preset)
        return times[length]

    def consider(size, codec, data, seconds):
        image = decode(size, size, codec, data)
        error = display_error(reference, reference_edges, image)
        candidates.append((error, seconds, ColorPicture(image, codec, data)))

    for size in QUICK_SIZES:
        image = target.resize((size, size), resampling)
        indexed = exact_circle_palette(image)
        if indexed:
            codec, data = indexed
            consider(size, codec, data, airtime(size, codec, data))
        if circle:
            for data in mask_candidates(image):
                consider(size, protocol.CIRCLE_MASKS, data, airtime(size, protocol.CIRCLE_MASKS, data))
            raster = tile_atlas(image)
            codec = protocol.CIRCLE_JPEG
        else:
            raster = extend_edges(image)
            codec = protocol.JPEG
        for quality in QUICK_QUALITIES:
            data = jpeg(raster, quality)
            seconds = airtime(size, codec, data)
            if seconds <= QUICK_AIRTIME or quality == QUICK_QUALITIES[-1]:
                consider(size, codec, data, seconds)
                break

    fitting = [entry for entry in candidates if entry[1] <= QUICK_AIRTIME]
    if not fitting:
        return min(candidates, key=lambda entry: (entry[1], entry[0]))[2]
    candidates = fitting
    best = min(error for error, _, _ in candidates)
    # Prefer the shorter send when both versions are very close to the best match.
    comparable = (entry for entry in candidates if entry[0] <= best * 1.01)
    return min(comparable, key=lambda entry: (entry[1], entry[0]))[2]


def prepare(source, mode, quality="Balanced", preset=None, *, circle=True, coded=False):
    rgba = ImageOps.exif_transpose(source).convert("RGBA")
    background = Image.new("RGBA", rgba.size, "black")
    background.alpha_composite(rgba)
    source = background.convert("RGB")
    side = min(source.size)
    left, top = (source.width-side)//2, (source.height-side)//2
    source = source.crop((left, top, left+side, top+side))
    source = extend_edges(source)
    exact_palette = source.getcolors(16) is not None
    resampling = Image.Resampling.NEAREST if exact_palette else Image.Resampling.LANCZOS
    target = source.resize((SIZE, SIZE), resampling)
    if mode == QUICK:
        return quick_picture(target, resampling, preset or protocol.DEFAULT_PRESETS[protocol.PRESETS[0]], circle, coded)

    codec = protocol.CIRCLE_JPEG if circle else protocol.JPEG
    encoded = jpeg(tile_atlas(target) if circle else extend_edges(target), QUALITIES[quality])
    if circle:
        reference = target.convert("YCbCr")
        edges = luma_edges(reference)
        for data in mask_candidates(target):
            if len(data) < len(encoded):
                decoded = decode(SIZE, SIZE, protocol.CIRCLE_MASKS, data)
                if display_error(reference, edges, decoded) <= MASK_ERROR[quality]:
                    codec, encoded = protocol.CIRCLE_MASKS, data
    indexed = exact_circle_palette(target) if exact_palette else None
    if indexed and len(indexed[1]) < len(encoded):
        codec, encoded = indexed
    if len(encoded) > protocol.COLOR_LIMIT:
        raise ValueError("This photo exceeds the receiver limit. Choose smaller file.")
    return ColorPicture(decode(SIZE, SIZE, codec, encoded), codec, encoded)


def photo_preview(image, diameter):
    """Show the LCD's pixel scaling inside an antialiased circular edge."""
    size = (diameter, diameter)
    resampling = Image.Resampling.NEAREST if diameter >= SIZE else Image.Resampling.LANCZOS
    rendered = lcd_pixels(image).resize(size, resampling)

    mask_size = diameter * 4
    mask = circle_mask(mask_size)
    rendered.putalpha(mask.resize(size, Image.Resampling.LANCZOS))
    return rendered


# IBM VGA font8x8_basic, shared with the receiver TextScreen.h.
GLYPHS = bytes.fromhex("""
0000000000000000183c3c1818001800363600000000000036367f367f3636000c3e031e301f0c00006333180c666300
1c361c6e3b336e000606030000000000180c0606060c1800060c1818180c060000663cff3c660000000c0c3f0c0c0000
00000000000c0c060000003f0000000000000000000c0c006030180c060301003e63737b6f673e000c0e0c0c0c0c3f00
1e33301c06333f001e33301c30331e00383c36337f3078003f031f3030331e001c06031f33331e003f3330180c0c0c00
1e33331e33331e001e33333e30180e00000c0c00000c0c00000c0c00000c0c06180c0603060c180000003f00003f0000
060c1830180c06001e3330180c000c003e637b7b7b031e000c1e33333f3333003f66663e66663f003c66030303663c00
1f36666666361f007f46161e16467f007f46161e16060f003c66030373667c003333333f333333001e0c0c0c0c0c1e00
7830303033331e006766361e366667000f06060646667f0063777f7f6b63630063676f7b736363001c36636363361c00
3f66663e06060f001e3333333b1e38003f66663e366667001e33070e38331e003f2d0c0c0c0c1e003333333333333f00
33333333331e0c006363636b7f7763006363361c1c3663003333331e0c0c1e007f6331184c667f001e06060606061e00
03060c18306040001e18181818181e00081c36630000000000000000000000ff0c0c18000000000000001e303e336e00
0706063e66663b0000001e3303331e003830303e33336e0000001e333f031e001c36060f06060f0000006e33333e301f
0706366e666667000c000e0c0c0c1e00300030303033331e070666361e3667000e0c0c0c0c0c1e000000337f7f6b6300
00001f333333330000001e3333331e0000003b66663e060f00006e33333e307800003b6e66060f0000003e031e301f00
080c3e0c0c2c18000000333333336e0000003333331e0c000000636b7f7f3600000063361c36630000003333333e301f
00003f190c263f00380c0c070c0c38001818180018181800070c0c380c0c07006e3b000000000000
""")


def text_lines(message):
    lines = []
    for paragraph in message.replace("\r", "").split("\n"):
        line = "".join(char if " " <= char <= "~" else "?" for char in paragraph)
        lines.extend(line[i:i+TEXT_COLUMNS] for i in range(0,len(line),TEXT_COLUMNS))
        if not line:
            lines.append("")
    return lines


def text_screen(lines):
    screen = Image.new("RGB", (SIZE, SIZE), "black")
    draw = ImageDraw.Draw(screen)
    top = (SIZE - 16 * len(lines)) // 2
    for line_number, line in enumerate(lines):
        left = (SIZE - 16 * len(line)) // 2
        for letter, char in enumerate(line):
            start = (ord(char) - 32) * 8
            for row, bits in enumerate(GLYPHS[start:start+8]):
                for col in range(8):
                    if bits & (1 << col):
                        x = left + letter * 16 + col * 2
                        y = top + line_number * 16 + row * 2
                        draw.rectangle((x,y,x+1,y+1),fill="white")
    screen.putalpha(SCREEN_MASK)
    return screen


EFFECT_FRAME_MS = 50  # Matches FRAME_MS in tools/build_effects.py.


@lru_cache(maxsize=1)
def effect_assets():
    data = Path(__file__).with_name("effects.bin").read_bytes()
    header = struct.Struct("<4sBB3B")
    magic, side, colors, *counts = header.unpack_from(data)
    if magic != b"WFX1" or side > SIZE:
        raise ValueError("Invalid Library artwork")
    index = struct.Struct(f"<{sum(counts)+1}I")
    offsets = index.unpack_from(data, header.size)
    return side, colors, counts, offsets, data[header.size+index.size:]


@lru_cache(maxsize=64)
def _effect_frame(index):
    side, colors, _, offsets, compressed = effect_assets()
    raw = zlib.decompress(compressed[offsets[index]:offsets[index+1]], wbits=-15)
    palette = struct.unpack_from(f"<{colors}H",raw)
    pixels = Image.frombytes("P",(side,side),raw[colors*2:])
    pixels.putpalette([channel for color in palette for channel in rgb888(color)])
    return lcd_pixels(pixels.convert("RGB"))


def effect_image(effect, phase):
    if effect == 4:
        return Image.new("RGB",(SIZE,SIZE),"black")
    _, _, counts, _, _ = effect_assets()
    return _effect_frame(sum(counts[:effect-1])+phase%counts[effect-1])
