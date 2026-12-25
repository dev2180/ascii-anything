# Contributing

## Set up

```bash
sudo apt install build-essential zlib1g-dev ffmpeg python3-numpy
git clone https://github.com/dev2180/ascii-anything
cd ascii-anything
make test
```

For the browser player, also run `npm install`.

## Where things are

| Path | What it holds |
|---|---|
| `src/aa.c` | The engine: cells, diff, escape codes, binary protocol |
| `web/` | Browser player and its server |
| `tests/check.py` | Decodes the output and checks the picture |
| `docs/ARCHITECTURE.md` | How the stages fit together, and the protocol format |

## Making a change

1. For anything large, open an issue first so we can agree on the approach.
2. Branch from `main` and keep each pull request to one change.
3. Run `make test`. It must pass, with no compiler warnings.
4. If you touch speed or quality, include numbers from before and after:

   ```bash
   ./aa clip.mp4 -c 240 -r 67 --bench --psnr > /dev/null
   ```

   Report both KB per frame and PSNR. A smaller stream with a worse picture is a trade-off, not a free win. `--psnr` covers `half` and `quad` only; for `ascii`, include a screenshot.
5. If you change the binary protocol, update `src/aa.c`, `web/play.html`, `tests/check.py` and `docs/ARCHITECTURE.md` together.

## Adding a drawing style

Write a `cell_yourstyle` function that turns one block of pixels into a `Cell`. Add its block size to `PW` and `PH`, its name to the mode enum and its flag in `main`. If it uses new glyphs, `emit` and `cell_err` need to know how they look. Then add the style to `tests/check.py`.

## Code style

Plain C, four spaces, no new dependencies without a discussion. Comments explain why, not what.

By contributing, you agree that your work is released under the MIT licence.
