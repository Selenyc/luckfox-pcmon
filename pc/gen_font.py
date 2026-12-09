"""从开源等宽字体生成点阵字库 board/src/font.h。

字体来源：默认按下面的候选列表在系统常见位置找一个开源等宽字体，
也可以用 --font 指定任意字体文件。只用 ASCII 32~126，生成两种大小：
  font_8x16 ：每行 1 个字节，最高位是最左边的像素，用来写小字
  font_16x32：每行 1 个 uint16，最高位是最左边的像素，用来写大字
大字单独渲染，比把小字放大 2 倍边缘更平滑。

字号是自动定的：从最大字号往下试，直到最宽的字符不超过格子宽度为止，
这样换字体不用手工调字号。需要 Pillow（见 requirements-dev.txt）。

用法：python gen_font.py [--font 字体文件] [--out board/src/font.h] [--preview preview.png]
"""
import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

FIRST, LAST = 32, 126
THRESHOLD = 110  # 灰度大于这个值就算点亮

# 候选开源等宽字体：(名字, 许可证, 常见安装路径)，按顺序找第一个存在的。
# 许可证都是允许自由使用、修改、再分发的（OFL / Bitstream Vera 衍生许可）。
FONT_CANDIDATES = [
    ("Cascadia Mono", "SIL Open Font License 1.1", [
        r"C:\Windows\Fonts\CascadiaMono.ttf",
        "/usr/share/fonts/truetype/cascadia/CascadiaMono.ttf",
        "/usr/share/fonts/TTF/CascadiaMono.ttf",
    ]),
    ("DejaVu Sans Mono", "Bitstream Vera 衍生许可（DejaVu Fonts License）", [
        r"C:\Windows\Fonts\DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
    ]),
    ("Liberation Mono", "SIL Open Font License 1.1", [
        r"C:\Windows\Fonts\LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/liberation-mono/LiberationMono-Regular.ttf",
    ]),
    ("JetBrains Mono", "SIL Open Font License 1.1", [
        r"C:\Windows\Fonts\JetBrainsMono-Regular.ttf",
        "/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf",
    ]),
]


def pick_font(explicit):
    """返回 (字体文件路径, 字体名, 许可证)。--font 给了就只用它。"""
    if explicit:
        path = Path(explicit)
        if not path.is_file():
            raise SystemExit(f"字体文件不存在：{path}")
        for name, lic, paths in FONT_CANDIDATES:
            if any(Path(p).name.lower() == path.name.lower() for p in paths):
                return path, name, lic
        return path, path.stem, "许可证以字体文件自带为准"
    for name, lic, paths in FONT_CANDIDATES:
        for p in paths:
            if Path(p).is_file():
                return Path(p), name, lic
    raise SystemExit("没找到候选开源等宽字体，请用 --font 指定字体文件")


def fit_font(path, w, max_size):
    """从 max_size 往下找最大的、字符不超出格子宽度的字号"""
    for size in range(max_size, 4, -1):
        font = ImageFont.truetype(str(path), size)
        widest = max(font.getlength(chr(c)) for c in range(FIRST, LAST + 1))
        if widest <= w:
            return font, size
    return ImageFont.truetype(str(path), 5), 5


def render(font, w: int, h: int):
    # 纵向按"所有字符墨迹的并集"居中，而不是按 ascent+descent 居中：
    # 不同字体的行高度差别很大，按行高度算容易把字顶出格子。
    top = min(font.getbbox(chr(c))[1] for c in range(FIRST, LAST + 1))
    bottom = max(font.getbbox(chr(c))[3] for c in range(FIRST, LAST + 1))
    y_off = (h - (bottom - top)) // 2 - top
    glyphs = []
    for code in range(FIRST, LAST + 1):
        ch = chr(code)
        img = Image.new("L", (w, h), 0)
        draw = ImageDraw.Draw(img)
        adv = font.getlength(ch)
        x_off = round((w - adv) / 2)
        draw.text((x_off, y_off), ch, fill=255, font=font)
        rows = []
        for y in range(h):
            bits = 0
            for x in range(w):
                if img.getpixel((x, y)) > THRESHOLD:
                    bits |= 1 << (w - 1 - x)
            rows.append(bits)
        glyphs.append(rows)
    return glyphs


def c_array(name: str, ctype: str, glyphs, w: int, h: int, digits: int) -> str:
    lines = [f"static const {ctype} {name}[{LAST - FIRST + 1}][{h}] = {{"]
    for i, rows in enumerate(glyphs):
        ch = chr(FIRST + i)
        shown = {"\\": "backslash", "'": "quote"}.get(ch, ch)
        vals = ", ".join(f"0x{r:0{digits}X}" for r in rows)
        lines.append(f"    {{{vals}}}, /* '{shown}' */")
    lines.append("};")
    return "\n".join(lines)


def preview(path: Path, glyphs, w: int, h: int, cols: int = 16):
    n = len(glyphs)
    img = Image.new("L", (cols * w, ((n + cols - 1) // cols) * h), 0)
    for i, rows in enumerate(glyphs):
        ox, oy = (i % cols) * w, (i // cols) * h
        for y, bits in enumerate(rows):
            for x in range(w):
                if bits & (1 << (w - 1 - x)):
                    img.putpixel((ox + x, oy + y), 255)
    img.resize((img.width * 3, img.height * 3), Image.NEAREST).save(path)


def main():
    ap = argparse.ArgumentParser(description="从开源等宽字体生成 board/src/font.h")
    ap.add_argument("--font", help="字体文件路径；不给就在候选列表里自动找")
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "board/src/font.h"))
    ap.add_argument("--preview", help="另存一张预览图（大字），同时存一张小字预览")
    args = ap.parse_args()

    font_path, font_name, font_license = pick_font(args.font)
    small_font, small_size = fit_font(font_path, 8, 16)
    big_font, big_size = fit_font(font_path, 16, 32)
    print(f"字体：{font_name}（{font_license}）{font_path}")
    print(f"字号：小字 {small_size}px（8x16），大字 {big_size}px（16x32）")

    small = render(small_font, 8, 16)
    big = render(big_font, 16, 32)

    header = f"""/*
 * font.h - 由 pc/gen_font.py 自动生成，不要手改
 * 字体：{font_name}，许可证：{font_license}
 * 字符范围 ASCII {FIRST}~{LAST}，下标 = 字符 - {FIRST}；每行最高位是最左边的像素
 * 小字 8x16 渲染字号 {small_size}px，大字 16x32 渲染字号 {big_size}px
 */
#ifndef FONT_H
#define FONT_H

#include <stdint.h>

#define FONT_FIRST {FIRST}
#define FONT_LAST {LAST}

"""
    body = c_array("font_8x16", "uint8_t", small, 8, 16, 2) + "\n\n" + c_array("font_16x32", "uint16_t", big, 16, 32, 4)
    # 固定用 LF 换行，和 .gitattributes 里的 eol=lf 一致，Windows 上生成也不会带 CRLF
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(header + body + "\n\n#endif\n")
    print(f"写入 {args.out}")
    if args.preview:
        preview(Path(args.preview), big, 16, 32)
        preview(Path(args.preview).with_name("preview_small.png"), small, 8, 16)
        print(f"预览图 {args.preview}")


if __name__ == "__main__":
    main()
