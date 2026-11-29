# Brands' marks

Marks for app tiles that belong to a brand, used with its makers' permission. Each is an app's `icon=` name in `src/icons.txt`, under "brands", and `scripts/make-icons.sh` puts it in the tiles' glyph font (`src/icons_40.c`) beside Lucide's glyphs, from `<name>.pgm`, an 8-bit greyscale image (white the glyph's ink) no bigger than 40 by 40 pixels, centred in the glyph's square, and in `src/brand_big.c` from `<name>-big.pgm`, for the home screen's 88-pixel tiles (its size is make-icons.sh's BRAND_BIG). A brand's mark is mostly drawn filled, where Lucide's glyphs are thin lines, so a mark the size of a Lucide glyph looks smaller beside it and one the size its makers draw it on their own icon (about two-thirds of it) looks too big: 48 pixels on a home tile and 34 in the Shop's rows sit between, beside Lucide's 34-pixel glyphs. `<name>.svg` is the mark as its makers publish it, and the images are made from it with librsvg and ImageMagick:

```
rsvg-convert -h 600 src/brand/<name>.svg | convert - -alpha extract -trim +repage -resize 34x34 -depth 8 pgm:src/brand/<name>.pgm
rsvg-convert -h 600 src/brand/<name>.svg | convert - -alpha extract -trim +repage -resize 48x48 -depth 8 pgm:src/brand/<name>-big.pgm
```

Each is drawn large, trimmed to the mark itself, and fitted to the size.

| Mark | Whose | Permission |
|---|---|---|
| `trmnl` | TRMNL Holdings LLC: the TRMNL glyph, from https://trmnl.com/brand (`glyph--black.svg`) | TRMNL told Andy they don't mind it being used for the TRMNL app's tile (29 November 2026). TRMNL is their trademark. |
