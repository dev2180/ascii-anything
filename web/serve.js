// node web/serve.js VIDEO [cols] [rows]   -> open http://localhost:8787
const http = require('http'), fs = require('fs'), path = require('path'), { spawn } = require('child_process');
const { WebSocketServer } = require('ws');
const [file, cols = '240', rows = '67'] = process.argv.slice(2);
if (!file) { console.error('use: node web/serve.js VIDEO [cols] [rows]'); process.exit(1); }
const srv = http.createServer((q, r) => { r.setHeader('content-type', 'text/html'); r.end(fs.readFileSync(path.join(__dirname, 'play.html'))); });
new WebSocketServer({ server: srv }).on('connection', ws => {
  const aa = spawn(path.join(__dirname, '..', 'aa'), [file, '-m', 'quad', '-c', cols, '-r', rows, '--wire']);
  let buf = Buffer.alloc(0);
  aa.stdout.on('data', d => {                      // cut the byte stream into frames, one message each
    buf = Buffer.concat([buf, d]);
    while (buf.length >= 4) { const n = buf.readUInt32LE(0); if (buf.length < 4 + n) break; ws.send(buf.subarray(4, 4 + n)); buf = buf.subarray(4 + n); }
  });
  aa.stdin.on('error', () => {}); aa.stderr.on('data', d => process.stderr.write(d));
  ws.on('message', () => aa.stdin.write('R')); ws.on('close', () => aa.kill()); aa.on('close', () => ws.close());
});
srv.listen(8787, '127.0.0.1', () => console.log('open http://localhost:8787'));
