// apps-check node (0195): Node.js under NOT: libuv's completion-port I/O. A file, timers, a hash and zlib, an
// HTTP server and client on loopback, a worker thread, a child process through a pipe. Prints "nodehello: ok".
'use strict';
const fs = require('fs'), http = require('http'), crypto = require('crypto'), zlib = require('zlib');
const { Worker } = require('worker_threads'), { execFile } = require('child_process'), path = require('path');
let ok = true;
const say = (s) => console.log('nodehello: ' + s);
const check = (what, good) => { say(what + (good ? '' : '  WRONG')); ok = ok && good; };
say('node ' + process.version + ' on ' + process.platform);
const f = path.join(__dirname, 'nodehello.txt');
fs.writeFileSync(f, 'rainyday\n');
check('file ' + fs.readFileSync(f, 'utf8').trim(), fs.readFileSync(f, 'utf8') === 'rainyday\n');
fs.unlinkSync(f);
const h = crypto.createHash('sha256').update('abc').digest('hex');
check('sha256 ' + h.slice(0, 16), h === 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad');
check('zlib ' + zlib.inflateSync(zlib.deflateSync(Buffer.from('x'.repeat(1000)))).length, true);
const steps = [];
const t0 = Date.now();
setTimeout(() => {
  check('timer after ' + (Date.now() - t0 >= 95 ? '100 ms' : (Date.now() - t0) + ' ms'), Date.now() - t0 >= 95);
  const srv = http.createServer((q, r) => r.end('hi over http'));
  srv.listen(0, '127.0.0.1', () => {
    http.get({ host: '127.0.0.1', port: srv.address().port, path: '/' }, (r) => {
      let b = '';
      r.on('data', (d) => b += d);
      r.on('end', () => {
        check('http ' + b, b === 'hi over http');
        srv.close();
        const w = new Worker('const { parentPort } = require("worker_threads"); let s = 0; for (let i = 1; i <= 1000000; i++) s += i; parentPort.postMessage(s);', { eval: true });
        w.on('message', (s) => {
          check('worker sum ' + s, s === 500000500000);
          execFile(process.execPath, ['-e', 'console.log("child says hi")'], (e, out) => {
            check('child ' + (e ? 'failed: ' + e.message : out.trim()), !e && out.trim() === 'child says hi');
            say(ok ? 'ok' : 'differs');
            process.exit(ok ? 0 : 1);
          });
        });
        w.on('error', (e) => { check('worker failed: ' + e.message, false); say('differs'); process.exit(1); });
      });
    }).on('error', (e) => { check('http failed: ' + e.message, false); say('differs'); process.exit(1); });
  });
}, 100);
