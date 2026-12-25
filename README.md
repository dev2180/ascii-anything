# ascii anything

[![test](https://github.com/dev2180/ascii-anything/actions/workflows/test.yml/badge.svg)](https://github.com/dev2180/ascii-anything/actions/workflows/test.yml)

Plays videos and images as terminal characters, in real time. One C engine, plus a small browser player.

![The same photo as source, half blocks, quad blocks and ASCII](docs/preview.png)

## Quick start

Needs Linux or WSL2 with gcc, make, zlib and ffmpeg.

```bash
sudo apt install build-essential zlib1g-dev ffmpeg
make
./aa movie.mp4
```

Anything ffmpeg can open works, including images and network streams. Press `q` or Ctrl+C to quit a video, Enter to close an image.

| Option | Meaning | Default |
|---|---|---|
| `-m half\|quad\|ascii` | Drawing style | `quad` |
| `-c`, `-r` | Columns and rows | terminal size |
| `-f` | Frames per second | 30 |
| `-t` | Colour difference to ignore, 0-255. Higher is faster and rougher | 6 |
| `-b` | Fixed KB per frame, instead of adapting | adapts |
| `--bench` | Run flat out and report timings | off |

### In the browser

```bash
npm install
node web/serve.js movie.mp4      # then open http://localhost:8787
```

### Over a network

Send ordinary video and turn it into characters on the viewer's side:

```bash
# viewer
./aa 'tcp://0.0.0.0:9100?listen'
# sender
ffmpeg -re -i movie.mp4 -c:v libx264 -tune zerolatency -f mpegts tcp://VIEWER:9100
```

The stream has no password or encryption, so use it only on a network you trust.

## How it works

1. **Decode:** ffmpeg turns the input into pixels.
2. **Cells:** each block of pixels becomes one character and its colours.
3. **Diff:** cells that already look right are skipped. The rest use the cheapest escape codes that paint the same picture.
4. **Write:** each frame goes out as one synchronized update.
5. **Feedback:** `aa` asks the terminal for its cursor position after every frame. The reply shows how fast the terminal is keeping up, and the byte budget per frame grows or shrinks to match. When it is short, the most wrong cells go first.

The browser player uses a binary protocol instead of escape codes: motion vectors for blocks that moved, then only the cells the motion got wrong, compressed with deflate. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the format.

## Measurements

One 640x272 street clip, drawn at 240x67 characters in `quad` style. PSNR compares the result with the source; higher is closer.

| Route | KB per frame | PSNR |
|---|---|---|
| Escape codes, first version | 239 | 40.6 dB |
| Escape codes, now | 97 | 38.9 dB |
| Binary protocol | 18 | 39.4 dB |
| VP9, realtime | 1.8 | 40.1 dB |
| H.265, low latency | 1.3 | 38.6 dB |
| AV1, realtime | 1.3 | 38.3 dB |

Real video codecs win by about ten times, which is why network streaming sends video. The binary protocol is for the last step, onto the screen.

On a simulated terminal that accepts 2 MB/s, a 300-frame clip where everything moves went from 37 frames shown to 288, with a softer picture. Real terminals vary a lot, and these have not been measured yet.

## Not done yet

- Sound
- Webcam and YouTube input
- A better `ascii` style: small sizes are hard to read
- `ascii` style in the browser player
- Native Windows build

## Contributing

Help is welcome, and the list above is a good place to start. [CONTRIBUTING.md](CONTRIBUTING.md) covers setup, tests and what a pull request needs.

## Licence

[MIT](LICENSE)

The preview photo is Chelsea the cat, from the scikit-image sample data.
