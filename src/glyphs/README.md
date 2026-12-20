# Our own glyphs

Glyphs for app tiles that Lucide hasn't, drawn as Lucide's are, on its 24-unit grid with 2-unit round strokes, so they sit beside its glyphs as one of them. Each is an app's `icon=` name in `src/icons.txt`, and `scripts/make-icons.sh` puts it in the tiles' glyph font (`src/icons_40.c`) beside Lucide's glyphs, from `<name>.pgm`, an 8-bit greyscale image of 40 by 40 pixels (white the glyph's ink). Lucide's font draws its 24 units in 40 pixels, so the whole square drawn at that size lands where a Lucide glyph would, to within its anti-aliasing. Unlike a brand's mark (`src/brand/`), it's drawn at the same size on every tile. `<name>.svg` is the drawing, and the image is made from it with librsvg and ImageMagick (in Debian trixie, as the rest of the glyphs are):

```
rsvg-convert -w 40 -h 40 src/glyphs/<name>.svg | convert - -alpha extract -depth 8 pgm:src/glyphs/<name>.pgm
```

| Glyph | What it is |
|---|---|
| `teletext` | Lucide's `tv`, with a page of teletext on its screen: a page number and its heading, and a line of text ending in a dot. Teletext's tile. |
