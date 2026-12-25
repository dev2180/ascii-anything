# Architecture

```
ffmpeg -> pixels -> cells -> diff -> escape codes -> terminal
                         \-> motion + diff -> binary frames -> web/play.html
```

## Cells

A `Cell` is a glyph, a foreground colour and a background colour. Every drawing style produces cells, and everything after that works only with cells.

- `half`: 1x2 pixels, drawn exactly with an upper half block.
- `quad`: 2x2 pixels. All 8 ways to split the block into two flat colours are tried, and the one with the least error wins.
- `ascii`: 4x8 pixels. A strong edge becomes `| - / \`; anything else becomes a character of matching density.

## Diff

`shown` holds what the terminal really displays. New cells are compared with it, not with the previous frame, so small ignored differences cannot add up.

`cell_err` compares painted quadrants rather than glyphs: the left half red on blue is the same picture as the right half blue on red. `pick` uses that freedom to choose whichever form needs the fewest colour changes.

## Keeping up with the terminal

After each frame `aa` sends `ESC[6n`, a request for the cursor position, and waits for the reply. If it takes more than 60% of a frame's time, the byte budget is cut; otherwise it grows slowly. This is the rule TCP uses for congestion.

When the budget is short, cells with the largest error go first. Skipped cells gain priority each frame, so none waits forever. If a frame is already late, it is dropped.

The reply shows that the terminal has read the frame, not that it has been painted.

## Binary protocol

Enabled with `--wire`, for `half` and `quad`. Each frame on stdout is:

| Field | Size |
|---|---|
| Length of the compressed part, little-endian | 4 bytes |
| zlib-compressed body | that many bytes |

`web/serve.js` removes the length and sends each body as one WebSocket message.

The body, in order:

| Field | Size |
|---|---|
| Columns `W`, rows `H`, little-endian | 2 + 2 bytes |
| Mode: 0 `half`, 1 `quad` | 1 byte |
| Motion vector x, y for each 8x8-cell block, stored plus 8, in pixels | 2 bytes per block |
| Changed-cell bitmap, lowest bit first | `ceil(W*H/8)` bytes |
| Glyph for each changed cell | `n` bytes |
| Six colour planes: foreground R, G, B, then background R, G, B | `6n` bytes |

Each colour byte is the difference from the previous changed cell in the same plane, divided by 4. Every plane starts from 2.

A glyph is four bits: 1 top left, 2 top right, 4 bottom left, 8 bottom right. A set bit is painted in the foreground colour.

To decode, copy each block from the *previous* picture at its motion vector, then paint the changed cells on top. The first frame sends every cell.

The receiver replies with one byte, `R`, per frame. Up to 4 frames may be unanswered.
