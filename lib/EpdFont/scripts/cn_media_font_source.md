# Chinese glyph additions for music and XiaoZhi

The music/XiaoZhi translations add five required ideographs: **听歌活激答**.
`cn_i18n_chars.txt` grows from 844 to 849 characters. All five already belong
to the common pool, so `cn_common_chars.txt` remains byte-identical at 3517
characters and the existing 8/10/12 pt fonts already contain them.

Only the 14/16/18 pt i18n fonts were rerasterized through the existing
`fontTools.subset` → `fontconvert.py --2bit` pipeline. Their raw bitmap tables
grow by 959, 1242 and 1577 bytes respectively (3778 bytes total). Comparison
against the prior headers verifies that every pre-existing glyph's metrics and
bitmap bytes remain identical. Six-size validation also checks nonempty metrics,
valid bitmap bounds and visible ink for every required Chinese character.

Source font:

- Official [Noto CJK SC Regular OTF](https://github.com/notofonts/noto-cjk/blob/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/OTF/SimplifiedChinese/NotoSansCJKsc-Regular.otf).
- Repository commit: `f8d157532fbfaeda587e826d4cd5b21a49186f7c`.
- Font version: Noto Sans CJK SC Regular 2.004; SIL Open Font License 1.1.
- Source bytes: 16,437,364.
- SHA-256: `2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b`.
- The unmodified source was placed at the build script's ignored path
  `../builtinFonts/source/NotoSansSC/NotoSansSC-Regular.otf`; OFL text was kept
  beside it. The downloaded source is not added to the firmware repository.
- Generator environment: fontTools 4.63.0, freetype-py 2.5.1 / FreeType 2.13.2.

`build_cn_charset.py --top 3500` now requires only the Python standard library:
ranking cannot change the selected set when the whole pool is retained. A
smaller `--top` still imports wordfreq and retains its Zipf-ranking behavior.
`test_cn_charset_generator.py` exercises both paths, including a full generation
with Python `-S` (no installed packages).

Reproduce from the repository root with the normal six-size script, or rerun
only the changed i18n sizes as follows (the latter was used for this update):

```sh
python3 lib/EpdFont/scripts/build_cn_charset.py --top 3500 \
  --require-from lib/I18n/translations/chinese.yaml \
  --require-from lib/EpdFont/scripts/cn_almanac_chars.txt

cd lib/EpdFont/scripts
python3 -m fontTools.subset ../builtinFonts/source/NotoSansSC/NotoSansSC-Regular.otf \
  --output-file=instanced_fonts/NotoSansSC/NotoSansSC-Regular.i18nonly.otf \
  --text-file=cn_i18n_chars.txt \
  --unicodes='U+0020-007E,U+00A0-00FF,U+2010-2026,U+3000-303F,U+FF00-FF9F,U+FFA1-FFEF,U+FFFD' \
  --layout-features='*' --notdef-outline --recommended-glyphs --no-hinting \
  --drop-tables+=DSIG,GSUB,GPOS
for size in 14 16 18; do
  python3 fontconvert.py "notosans_cjk_$size" "$size" \
    instanced_fonts/NotoSansSC/NotoSansSC-Regular.i18nonly.otf --2bit \
    --additional-intervals 0x4E00,0x9FFF --additional-intervals 0x3000,0x303F \
    --additional-intervals 0xFF00,0xFFEF > "../builtinFonts/notosans_cjk_$size.h.tmp"
  test -s "../builtinFonts/notosans_cjk_$size.h.tmp" && \
    mv "../builtinFonts/notosans_cjk_$size.h.tmp" "../builtinFonts/notosans_cjk_$size.h"
done
python3 share-cn-font-intervals.py --check
```

The 1.1.11 NetEase experiment additionally requires **易乐云**. They already
exist in the common 3517-glyph pool (8/10/12 pt remain unchanged). The 14/16/18 pt
i18n fonts were generated with the same pinned source and pipeline, now covering
852 required ideographs. The six-size coverage test verifies their actual ink.
