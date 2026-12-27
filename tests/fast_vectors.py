"""Generate Windows-independent cross-language fixtures for the modem."""
from pathlib import Path
import random
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"desktop"))
from PIL import Image, ImageDraw
from hangman import Round
import protocol as p
import pictures as pic
from round_display import prepare, QUICK, text_lines, text_screen, mask_candidates, decode, rgb565, tiles

out=Path(sys.argv[1])
out.mkdir(parents=True,exist_ok=True)
randomizer=random.Random(321)
raw=randomizer.randbytes(1024)
job=0x1234abcd
result=[]
for frame in p.frames(raw,128,64,0,0,raw):
    result.append(f"{frame.kind} {frame.index} {frame.wire(job).hex()}")
(out/"wire.txt").write_text("\n".join(result),encoding="ascii")
(out/"raw.txt").write_text(raw.hex(),encoding="ascii")

tests=[]
for trial in range(500):
    word=p.rs_encode(randomizer.randbytes(randomizer.randint(3,98)))
    damaged=bytearray(word)
    errors=trial%5
    erased=(trial//5)%(9-2*errors)
    locations=randomizer.sample(range(len(word)),min(len(word),errors+erased))
    assert len(locations)>=erased
    mask=bytearray(len(word))
    for i,index in enumerate(locations):
        damaged[index]^=randomizer.randrange(1,256)
        if i<erased:
            mask[index]=1
    tests.append(f"{word.hex()} {damaged.hex()} {mask.hex()}")
(out/"rs.txt").write_text("\n".join(tests),encoding="ascii")

tests=[]
prepared=[]
for i in range(15):
    w,h=((128,128),(128,64),(64,64),(32,32))[i%4]
    image=Image.new("1",(w,h),i%2)
    draw=ImageDraw.Draw(image)
    for _ in range(i*3):
        a,b=randomizer.randrange(w),randomizer.randrange(h)
        draw.rectangle((a,b,randomizer.randrange(a,w),randomizer.randrange(b,h)),fill=randomizer.randrange(2))
    opts=list(pic.options(image))+list(pic.geometry_options(image))
    for codec,encoded in opts:
        if len(encoded)<=2048:
            prepared.append(pic.Picture(image,codec,encoded,i%2))
    if i%4==0:
        gray=Image.frombytes("L",(w,h),randomizer.randbytes(w*h))
        prepared.extend(pic.fast(gray,104,bool(i%2),i%2))
for obj in prepared:
    w,h=obj.image.size
    crc=p.bitmap_crc(w,h,obj.canonical)
    meta=p.MANIFEST.pack(1,w,h,obj.view,obj.codec,len(obj.encoded),crc)
    oled=pic.pages(pic.display(obj.image,obj.view)).hex()
    tests.append(f"{meta.hex()} {obj.encoded.hex()} {obj.canonical.hex()} {oled}")
(out/"images.txt").write_text("\n".join(tests),encoding="ascii")

# Exercise the high chunk byte, both modem block sizes, and a one-frame icon.
icon = prepare(Image.new("RGB",(40,40),"black"),QUICK)
fixtures = []
for is_range,data,codec in (
    (False,randomizer.randbytes(26000),p.JPEG),
    (True,randomizer.randbytes(4700),p.JPEG),
    (False,icon.encoded,icon.codec),
):
    size = icon.image.width if codec != p.JPEG else 240
    frames = p.color_frames(size,size,codec,data,range_mode=is_range)
    fixtures.append(f"{20 if is_range else 96} {len(frames)} {data.hex()}")
    for frame in frames:
        fixtures.append(f"{frame.kind} {frame.index} {frame.payload.hex()}")
(out/"color.txt").write_text("\n".join(fixtures),encoding="ascii")

coded = []
for length in (1,350,1626,2217,p.COLOR_LIMIT):
    data = randomizer.randbytes(length)
    frames = p.coded_color_frames(240,240,p.JPEG,data)
    coded.append(f"{len(frames)} {data.hex()}")
    coded.extend(f"{f.kind} {f.index} {f.payload.hex()}" for f in frames)
    if length==350:
        wire = [data.hex()] + [f"{f.kind} {f.index} {f.wire(job).hex()}" for f in frames]
        (out/"coded-color-wire.txt").write_text("\n".join(wire),encoding="ascii")
(out/"coded-color.txt").write_text("\n".join(coded),encoding="ascii")

logo=Image.new("RGB",(240,240),"white")
draw=ImageDraw.Draw(logo)
draw.ellipse((0,0,239,239),outline="black",width=2)
draw.ellipse((80,55,155,187),fill="gold")
draw.polygon(((15,125),(226,99),(192,127),(44,135)),fill="black")
circles=[]
for image in (logo, logo.resize((119,119),Image.Resampling.NEAREST)):
    side=image.width
    encoded=list(mask_candidates(image))[-1]
    decoded=decode(side,side,p.CIRCLE_MASKS,encoded)
    pixels=b"".join(rgb565(*color).to_bytes(2,"little") for color in decoded.get_flattened_data())
    mapping=bytes(coordinate for pair in tiles(side) for coordinate in pair)
    circles.append(f"{side} {encoded.hex()} {pixels.hex()} {mapping.hex()}")
(out/"circles.txt").write_text("\n".join(circles),encoding="ascii")

layouts=[]
for message in ("HELLO", "HELLO\nunderwater", "123456789012\nnext",
                "123456789012A\n", "color\r\nwave \U0001f30a",
                "\n".join(["ABCDEFGHIJKL"]*8)):
    screen=text_screen(text_lines(message))
    pages=bytes(sum(bool(screen.getpixel((2*x,56+2*(8*y+row)))[0])<<row
                    for row in range(8)) if x<120 else 0
                for y in range(8) for x in range(128))
    layouts.append(f"{message.encode('utf-8').hex()} {pages.hex()}")
(out/"text.txt").write_text("\n".join(layouts),encoding="ascii")

boards=[]
for guesses in ("", "T", "TA", "TAB", "TABC", "TABCD", "TABCDF", "TABCDFG", "TELR"):
    board=Round.start("LETTER")
    for letter in guesses:
        board=board.guess(letter)
    frame=p.Frame(p.COLOR_ICON,0,board.encode())
    boards.append(f"{frame.wire(job).hex()} {board.visible_word} {board.misses} {int(board.won)}")
(out/"hangman.txt").write_text("\n".join(boards),encoding="ascii")

