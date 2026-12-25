"""Replays aa's output like a receiver would and checks the picture it leaves behind.

escape codes: skipping unchanged cells must look the same (within tolerance) as sending every cell.
wire protocol: a decoder written only from the format must rebuild a picture close to the source.
"""
import os, re, subprocess, tempfile, zlib
import numpy as np

W, H, TOL = 120, 40, 6
AA = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'aa')
Q = " ▘▝▀▖▌▞▛▗▚▐▜▄▙▟█"

def aa(clip, mode, *extra):
    return subprocess.run([AA, clip, '-m', mode, '-c', str(W), '-r', str(H), '--bench', *extra],
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True).stdout

def terminal(stream):
    g = np.full((H, W), ' ', dtype='<U1'); F = np.zeros((H, W, 3), int); B = np.zeros((H, W, 3), int)
    x = y = 0; fg = [0] * 3; bg = [0] * 3
    for m in re.finditer(r'\x1b\[(\??)([\d;]*)([A-Za-z])|(.)', stream.decode(), re.S):
        if m[4]:
            g[y, x] = m[4]; F[y, x] = fg; B[y, x] = bg; x += 1; continue
        if m[1]: continue
        a = [int(v or 0) for v in m[2].split(';')]
        if m[3] == 'H': y, x = a[0] - 1, a[1] - 1
        elif m[3] == 'C': x += a[0] or 1
        elif m[3] == 'm':
            i = 0
            while i < len(a):
                if a[i] == 0: fg = [0] * 3; bg = [0] * 3; i += 1
                elif a[i] == 38: fg = a[i + 2:i + 5]; i += 5
                else: bg = a[i + 2:i + 5]; i += 5
    return g, F, B

def paint(t):
    g, F, B = t; n = np.vectorize(Q.index)(g)
    return np.stack([np.where((n >> i & 1)[..., None], F, B) for i in range(4)])

def wire(stream):
    img = None; at = 0
    while at < len(stream):
        size = int.from_bytes(stream[at:at + 4], 'little'); d = zlib.decompress(stream[at + 4:at + 4 + size]); at += 4 + size
        pw = 1 if d[4] == 0 else 2; w, h = W * pw, H * 2; o = 5
        if img is None: img = np.zeros((h, w, 3), np.uint8)
        old = img.copy()
        for by in range(0, h, 16):
            for bx in range(0, w, 8 * pw):
                mx, my = d[o] - 8, d[o + 1] - 8; o += 2
                bw, bh = min(8 * pw, w - bx), min(16, h - by)
                img[by:by + bh, bx:bx + bw] = old[by + my:by + my + bh, bx + mx:bx + mx + bw]
        nmap = (W * H + 7) // 8
        idx = np.flatnonzero(np.unpackbits(np.frombuffer(d, np.uint8, nmap, o), bitorder='little')[:W * H]); o += nmap
        n = len(idx); p = np.frombuffer(d, np.uint8, n * 7, o).reshape(7, n)
        col = ((2 + np.cumsum(p[1:].astype(int) << 2, axis=1)) & 255).astype(np.uint8)
        y, x = idx // W * 2, idx % W * pw
        for q in range(4):
            if pw == 1 and q & 1: continue
            img[y + (q >> 1), x + (q & 1)] = np.where(p[0] >> q & 1, col[:3], col[3:]).T
    return img

def source(clip, pw):
    vf = (f'scale={W*4}:{H*8}:force_original_aspect_ratio=decrease:flags=area,setsar=1,'
          f'pad={W*4}:{H*8}:(ow-iw)/2:(oh-ih)/2,scale={W*pw}:{H*2}:flags=area')
    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', clip, '-vf', vf, '-r', '30', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'],
                         stdout=subprocess.PIPE, check=True).stdout
    return np.frombuffer(raw, np.uint8).reshape(-1, H * 2, W * pw, 3)[-1]

with tempfile.TemporaryDirectory() as tmp:
    for name in ('testsrc2', 'mandelbrot'):
        clip = os.path.join(tmp, name + '.mp4')
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', f'{name}=s=640x360:r=30', '-t', '2',
                        '-pix_fmt', 'yuv420p', clip], check=True)
        for mode in ('half', 'quad', 'ascii'):
            a, b = terminal(aa(clip, mode)), terminal(aa(clip, mode, '--no-diff'))
            if mode == 'ascii':
                ink = b[0] != ' '
                assert (a[0] == b[0]).all(), (name, mode)
                err = abs(a[1] - b[1])[ink].max()
            else: err = abs(paint(a) - paint(b)).max()
            assert err <= TOL, (name, mode, err)
            print(f'ok  escape {name:10} {mode:5} worst colour error {err}')
        for mode in ('half', 'quad'):
            got, want = wire(aa(clip, mode, '--wire')), source(clip, 1 if mode == 'half' else 2)
            mse = ((got.astype(float) - want) ** 2).mean(); psnr = 10 * np.log10(65025 / mse)
            assert psnr > 25, (name, mode, psnr)
            print(f'ok  wire   {name:10} {mode:5} {psnr:.1f} dB vs source')
