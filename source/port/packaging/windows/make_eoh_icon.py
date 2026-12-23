"""Draws the Eyes of Heaven launcher icon (gold "EoH" in Anton on a purple tile) as .ico and .png.
Original artwork: nothing of the game's own art ships. Needs Pillow.
usage: make_eoh_icon.py launcher/eoh.ico launcher/eoh.png"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter, ImageFont

FONT = Path(__file__).resolve().parent.parent.parent / 'launcher' / 'Anton-Regular.ttf'
SIZES = (16, 24, 32, 48, 64, 128, 256)
BIG = 1024
PURPLE_TOP, PURPLE_BOTTOM = (0x8e, 0x3b, 0xd6), (0x24, 0x0b, 0x3d)  # the menu's accent, into ink
GOLD_TOP, GOLD_BOTTOM = (0xff, 0xe2, 0x8a), (0xd4, 0x9a, 0x1f)


def gradient(size, top, bottom):
    column = Image.new('RGB', (1, size))
    for y in range(size):
        t = y / (size - 1)
        column.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)))
    return column.resize((size, size))


def tile(radius):
    mask = Image.new('L', (BIG, BIG), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, BIG - 1, BIG - 1), radius=radius, fill=255)
    return mask


def lettering(text, height):
    """`text` in gold, its ink `height` px tall, cropped to its pixels."""
    font = ImageFont.truetype(str(FONT), height * 2)
    mask = Image.new('L', (BIG * 2, BIG * 2), 0)
    ImageDraw.Draw(mask).text((BIG // 4, BIG // 4), text, font=font, fill=255)
    mask = mask.crop(mask.getbbox())
    mask = mask.resize((round(mask.width * height / mask.height), height), Image.LANCZOS)
    gold = gradient(max(mask.size), GOLD_TOP, GOLD_BOTTOM).crop((0, 0) + mask.size)
    out = Image.new('RGBA', mask.size, (0, 0, 0, 0))
    out.paste(gold, mask=mask)
    return out


def icon(text, ink_height, max_width):
    base = Image.new('RGBA', (BIG, BIG), (0, 0, 0, 0))
    base.paste(gradient(BIG, PURPLE_TOP, PURPLE_BOTTOM), mask=tile(BIG // 6))
    # A thin gold rim just inside the edge.
    rim = Image.new('L', (BIG, BIG), 0)
    d = ImageDraw.Draw(rim)
    inset = BIG // 28
    d.rounded_rectangle((inset, inset, BIG - 1 - inset, BIG - 1 - inset), radius=BIG // 8,
                        outline=255, width=BIG // 64)
    base.paste(Image.new('RGBA', (BIG, BIG), GOLD_BOTTOM + (255,)), mask=rim)
    letters = lettering(text, ink_height)
    if letters.width > max_width:
        letters = letters.resize((max_width, round(letters.height * max_width / letters.width)), Image.LANCZOS)
    pos = ((BIG - letters.width) // 2, (BIG - letters.height) // 2)
    # A soft dark shadow under the letters so they lift off the purple.
    shadow = Image.new('RGBA', (BIG, BIG), (0, 0, 0, 0))
    shadow.paste(Image.new('RGBA', letters.size, (10, 0, 20, 200)), (pos[0] + BIG // 80, pos[1] + BIG // 60),
                 mask=letters.getchannel('A'))
    base.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(BIG // 90)))
    base.alpha_composite(letters, pos)
    return base


def frame(big, size):
    small = big.resize((size, size), Image.LANCZOS)
    return small.filter(ImageFilter.UnsharpMask(radius=1, percent=120, threshold=0)) if size <= 32 else small


def main(ico, png):
    full = icon('EoH', BIG * 46 // 100, BIG * 78 // 100)
    tiny = icon('E', BIG * 62 // 100, BIG * 70 // 100)  # three letters blur together at 16-24 px
    frames = [frame(tiny if size <= 24 else full, size) for size in SIZES]
    frames[-1].save(ico, sizes=[(s, s) for s in SIZES], append_images=frames[:-1])
    frames[-1].save(png)


if __name__ == '__main__':
    main(*sys.argv[1:3])
