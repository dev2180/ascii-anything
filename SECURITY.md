# Security

Please do not open a public issue for a security problem. Use **Report a vulnerability** on the repository's Security tab.

Two things to know:

- `aa` hands its input to ffmpeg, so keep ffmpeg up to date and be careful with files you do not trust.
- `web/serve.js` listens on this computer only and has no login. Do not expose it to the internet.
