"""Build the exact bytes shown in both OLED previews."""
from dataclasses import dataclass
from io import BytesIO
import zlib

from PIL import Image, ImageOps

RAW, DEFLATE, PREDICT, PACKBITS, GROUP4 = range(5)
GEOMETRY = 0x10
GRAY = 0x20
FIT, CROP = 0, 1
DIMENSIONS = ((128, 64), (64, 64), (32, 32), (128, 128))


@dataclass(frozen=True)
class Picture:
    image: Image.Image
    codec: int
    encoded: bytes
    view: int

    @property
    def canonical(self):
        return self.image.tobytes()


def raw_deflate(data):
    return zlib.compress(data, level=9, wbits=-15)


def xor_rows(data, stride):
    return bytes(b ^ (data[i-stride] if i >= stride else 0) for i,b in enumerate(data))


def strip(image, compression):
    buf = BytesIO()
    image.save(buf, "TIFF", compression=compression, rows_per_strip=image.height)
    packed = buf.getvalue()
    with Image.open(buf) as tiff:
        offsets, lengths = tiff.tag_v2[273], tiff.tag_v2[279]
        if len(offsets) != 1 or tiff.tobytes() != image.tobytes():
            return None
        return packed[offsets[0]:offsets[0]+lengths[0]]


def packbits(data):
    out = bytearray()
    start = 0
    while start < len(data):
        end = start+1
        while end < min(start+128,len(data)) and data[end] == data[start]:
            end += 1
        if end-start >= 3:
            out.extend((257-(end-start), data[start]))
        else:
            while end < min(start+128,len(data)) and len(set(data[end:end+3])) != 1:
                end += 1
            out.append(end-start-1)
            out.extend(data[start:end])
        start = end
    return bytes(out)


def decode_packbits(encoded):
    output = bytearray()
    i = 0
    while i < len(encoded):
        code = encoded[i]
        i += 1
        if code <= 127:
            output.extend(encoded[i:i+code+1])
            i += code+1
        elif code != 128:
            output.extend(bytes([encoded[i]])*(257-code))
            i += 1
    return bytes(output)


def options(image):
    raw = image.tobytes()
    stride = (image.width+7)//8
    predicted = xor_rows(raw,stride)
    packed = packbits(raw)
    if decode_packbits(packed) == raw:
        yield PACKBITS, packed
    for codec, source in ((DEFLATE,raw),(PREDICT,predicted)):
        packet = raw_deflate(source)
        if zlib.decompress(packet,wbits=-15) == source:
            yield codec, packet
    group4 = strip(image,"group4")
    if group4:
        yield GROUP4,group4
    yield RAW, raw


def geometry_options(image):
    bbox = image.getbbox()
    if not bbox:
        return
    left, top, _, _ = bbox
    crop = image.crop(bbox)
    w,h = crop.size
    for scale in (1,2,4):
        if w % scale or h % scale:
            continue
        small = crop.resize((w//scale,h//scale), Image.Resampling.NEAREST)
        if small.resize(crop.size,Image.Resampling.NEAREST).tobytes() != crop.tobytes():
            continue
        mirror = small.tobytes() == ImageOps.mirror(small).tobytes()
        flip = small.tobytes() == ImageOps.flip(small).tobytes()
        if not (mirror or flip or scale>1 or crop.size != image.size):
            continue
        core = small.crop((0,0,(small.width+1)//2 if mirror else small.width,
                           (small.height+1)//2 if flip else small.height))
        prefix = bytes((left,top,w,h,scale,int(mirror)+2*int(flip)))
        for codec, data in options(core):
            yield codec|GEOMETRY, prefix+data


def gray_source(image, size, view, zoom=1.0, anchor=(.5,.5)):
    source=ImageOps.exif_transpose(image).convert("RGBA")
    bg=Image.new("RGBA",source.size,"black")
    bg.alpha_composite(source)
    source=bg.convert("L")
    if zoom>1:
        w,h=source.size
        sw,sh=max(1,round(w/zoom)),max(1,round(h/zoom))
        x,y=round((w-sw)*anchor[0]),round((h-sh)*anchor[1])
        source=source.crop((x,y,x+sw,y+sh))
    if view == CROP:
        return ImageOps.fit(source,size,Image.Resampling.LANCZOS,centering=anchor)
    resized=ImageOps.contain(source,size,Image.Resampling.LANCZOS)
    canvas=Image.new("L",size)
    canvas.paste(resized,((size[0]-resized.width)//2,(size[1]-resized.height)//2))
    return canvas


def exact(gray, threshold, invert, dither, view):
    if dither:
        leveled=gray.point(lambda p: min(255,max(0,p+128-threshold)))
        image=leveled.convert("1",dither=Image.Dither.FLOYDSTEINBERG)
    else:
        image=gray.point(lambda p: 255 if p>=threshold else 0,mode="1")
    if invert:
        image=ImageOps.invert(image)
    return [Picture(image,codec,data,view) for codec,data in (*options(image),*geometry_options(image))
            if len(data)<=2048]


BAYER = (
    (0,48,12,60,3,51,15,63), (32,16,44,28,35,19,47,31),
    (8,56,4,52,11,59,7,55), (40,24,36,20,43,27,39,23),
    (2,50,14,62,1,49,13,61), (34,18,46,30,33,17,45,29),
    (10,58,6,54,9,57,5,53), (42,26,38,22,41,25,37,21),
)


def fast(gray, threshold, invert, view):
    w,h=gray.size
    scale=3/8
    sw,sh=round(w*scale/4)*4,round(h*scale/4)*4
    reduced=gray.resize((sw,sh),Image.Resampling.BOX)
    samples=[(3*min(255,max(0,v+128-threshold))+127)//255 for v in reduced.tobytes()]
    plane=bytes((samples[i]<<6)|(samples[i+1]<<4)|(samples[i+2]<<2)|samples[i+3]
                for i in range(0,len(samples),4))
    result=bytearray(w*h//8)
    for y in range(h):
        sy=min(sh-1,(y*sh+sh//2)//h)
        for x in range(w):
            sx=min(sw-1,(x*sw+sw//2)//w)
            on=int(samples[sy*sw+sx]*128>3*(2*BAYER[y%8][x%8]+1))^int(invert)
            result[y*(w//8)+x//8]|=on<<(7-x%8)
    image=Image.frombytes("1",(w,h),bytes(result))
    prefix=bytes((sw,sh,int(invert)))
    return [Picture(image,GRAY|RAW,prefix+plane,view),
            Picture(image,GRAY|DEFLATE,prefix+raw_deflate(plane),view),
            Picture(image,GRAY|PREDICT,prefix+raw_deflate(xor_rows(plane,sw//4)),view)]


def display(image,view):
    canvas=Image.new("1",(128,64))
    if image.height>64:
        if view==CROP:
            top=(image.height-64)//2
            image=image.crop((0,top,image.width,top+64))
        else:
            w,h=image.size
            # Same integer pixel mapping as the receiver.
            image=image.resize((w//2,h//2),Image.Resampling.NEAREST)
    canvas.paste(image,((128-image.width)//2,(64-image.height)//2))
    return canvas


def pages(image):
    width,height=image.size
    return bytes(sum(bool(image.getpixel((x,y+b)))<<b for b in range(8))
                 for y in range(0,height,8) for x in range(width))

