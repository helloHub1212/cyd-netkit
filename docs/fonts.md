# Fonts

`src/cjk_font.h` and `src/digit_font.h` hold 1-bit bitmap glyphs generated from
**Noto Sans CJK SC Regular** (SIL OFL 1.1, see `docs/OFL.txt`). The font file
itself is not stored in the repository (16 MB); download it from
<https://github.com/notofonts/noto-cjk> if you need to regenerate the headers.

```bash
python tools/gen_cjk_font.py   --font path/to/NotoSansCJKsc-Regular.otf
python tools/gen_digit_font.py --font path/to/NotoSansCJKsc-Regular.otf
```

Without `--font` the generators fall back to the first font they find on the
machine (Windows: Microsoft YaHei). **Only commit headers generated from a font
whose license allows redistribution** - the bitmap is a derivative of the glyphs.
