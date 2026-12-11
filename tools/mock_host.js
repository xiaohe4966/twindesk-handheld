// TwinDesk 掌机端联调用的假主机：完整走 peer 协议的 TLS/WSS 服务端。
// 用 TLS（自签证书）+ 证书指纹 pinning，和真实 Mac 端一致；指纹打印在 FP= 行。
// 用法: node tools/mock_host.js [port] [bind]
//   port=0 表示随机端口（打印 PORT=）；bind 默认 127.0.0.1。
//   MOCK_PAIRED="id:token" 可预置一个已配对设备，跳过配对直接测 hello 登录。
'use strict';

const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { execFileSync } = require('child_process');
const https = require('https');
const WebSocket = require('ws');

const SAS_LABEL = 'macshare-sas-v1';
const myId = 'mock-mac-0001';
const myName = 'MockMac';
const HEX64 = /^[0-9a-f]{64}$/;
const HEX32 = /^[0-9a-f]{32}$/;

function ensureCert() {
  const dir = path.join(os.tmpdir(), 'tdh-mock');
  fs.mkdirSync(dir, { recursive: true });
  const keyPath = path.join(dir, 'key.pem');
  const certPath = path.join(dir, 'cert.pem');
  if (!fs.existsSync(keyPath) || !fs.existsSync(certPath)) {
    execFileSync('openssl', [
      'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
      '-subj', '/CN=tdh-mock', '-keyout', keyPath, '-out', certPath,
    ], { stdio: 'ignore' });
  }
  return { key: fs.readFileSync(keyPath), cert: fs.readFileSync(certPath) };
}

// 与 C 端 td_ws 的指纹一致：对 DER 证书做 sha256（X509_digest），小写 hex。
function fingerprint(certPem) {
  return new crypto.X509Certificate(certPem).fingerprint256.replace(/:/g, '').toLowerCase();
}

// 与 shared/protocol.js 的 P.sasCode 同一算法（label 15 字节）。
function sasCode(fpHex, nwHex, nmHex) {
  const h = crypto.createHash('sha256');
  h.update(Buffer.from(SAS_LABEL, 'ascii'));
  h.update(Buffer.from(fpHex, 'hex'));
  h.update(Buffer.from(nwHex, 'hex'));
  h.update(Buffer.from(nmHex, 'hex'));
  const v = h.digest().readUInt32BE(0) % 1000000;
  return String(v).padStart(6, '0');
}

const { key, cert } = ensureCert();
const fp = fingerprint(cert);
const port = parseInt(process.argv[2] || '0', 10);
const bind = process.argv[3] || '127.0.0.1';
const seedPaired = process.env.MOCK_PAIRED || '';

const server = https.createServer({ key, cert });
const wss = new WebSocket.Server({ server });

server.listen(port, bind, () => {
  console.log(`FP=${fp}`);
  console.log(`PORT=${server.address().port}`);
});

wss.on('connection', (ws) => {
  console.log('[mock] client connected');
  let pending = null;       // 进行中的配对 {id,name,commit,nm,nw,code}
  let authed = false;       // hello 通过后为 true
  let remoteAllow = false;  // 电脑端的遥控开关（默认关，和新装的 Mac 一样）
  const paired = new Map(); // deviceId -> token
  if (seedPaired) {
    const i = seedPaired.indexOf(':');
    paired.set(seedPaired.slice(0, i), seedPaired.slice(i + 1));
  }

  const send = (o) => ws.send(JSON.stringify(o));
  const fail = (code, message) => send({ t: 'error', code, message });

  ws.on('message', (raw) => {
    let m;
    try { m = JSON.parse(raw.toString()); } catch { return; }
    console.log('[mock] <-', JSON.stringify(m));

    /* ---- hello 登录 ---- */
    if (m.t === 'hello') {
      pending = null;
      const token = paired.get(m.id);
      if (m.v !== 1 || !token || m.token !== token) {
        return fail('bad_token', 'Not paired with this Mac');
      }
      authed = true;
      return send({
        t: 'welcome', v: 1, macId: myId, macName: myName, os: 'mac',
        rc: 1, lanPort: server.address().port,
      });
    }

    /* ---- 配对：pair.start 先于其它配对消息 ---- */
    if (m.t === 'pair.start') {
      if (m.v !== 1 || typeof m.id !== 'string' || !m.id || !HEX64.test(m.commit || '')) {
        return fail('bad_message', 'pair.start needs id and commit');
      }
      if (pending) return fail('bad_message', 'Pairing already started');
      pending = {
        id: m.id, name: m.name, commit: m.commit,
        nm: crypto.randomBytes(16).toString('hex'), nw: null, code: null,
      };
      return send({ t: 'pair.nonce', nonce: pending.nm, os: 'mac' });
    }

    if (m.t === 'pair.reveal') {
      if (!pending) return fail('bad_message', '"pair.reveal" without pair.start');
      if (pending.code) return fail('pair_refused', 'Nonce does not match the commitment');
      if (!HEX32.test(m.nonce || '')) return fail('bad_message', 'reveal needs a 32-hex nonce');
      const commit = crypto.createHash('sha256').update(Buffer.from(m.nonce, 'hex')).digest('hex');
      if (commit !== pending.commit) {
        pending = null;
        return fail('pair_refused', 'Nonce does not match the commitment');
      }
      pending.nw = m.nonce;
      pending.code = sasCode(fp, pending.nw, pending.nm);
      console.log(`SAS ${pending.code}`);
      return;
    }

    if (m.t === 'pair.confirm') {
      if (!pending || !pending.code) return fail('bad_message', 'pair.confirm before pair.reveal');
      // 真实 Mac 要等用户点 Allow；联调里直接放行。
      const token = crypto.randomBytes(32).toString('hex');
      paired.set(pending.id, token);
      const { name, id } = pending;
      pending = null;
      console.log(`[mock] paired with ${name} (${id})`);
      return send({ t: 'pair.ok', token, macId: myId, macName: myName, os: 'mac' });
    }

    /* ---- 会话内的保活 ---- */
    if (m.t === 'ping') return send({ t: 'pong', ts: m.ts });
    if (m.t === 'idle') return;

    /* ---- 登录之后的遥控通道 ---- */
    if (m.t === 'remote.hello') {
      if (!authed) return fail('bad_message', '"remote.hello" is not allowed before welcome');
      // 和真实 Mac 一样：遥控开关没开时只回状态，不接管输入。
      if (!remoteAllow) {
        return send({
          t: 'remote.state', allowed: false, off: true,
          why: 'Remote is off on this computer: turn it on in TwinDesk’s Remote page there',
          voice: false, voiceWhy: 'Keyboard is off on this computer',
        });
      }
      return send({ t: 'remote.state', allowed: true, off: false, why: '', pad: false, text: true });
    }
    /* ---- 手机端请求电脑打开遥控开关（官方 Android 客户端同款） ---- */
    if (m.t === 'pair.sync') {
      if (!authed) return fail('bad_message', '"pair.sync" is not allowed before welcome');
      if (m.feature === 'remote' && m.dir === 'out') {
        remoteAllow = !!m.on;   // 真实 Mac 用 !!m.on，1/true 都算开
        console.log(`[mock] remote switch ${remoteAllow ? 'ON' : 'OFF'} (pair.sync)`);
        // 真实 Mac 的 pairsync.check() 会回报开关状态。
        return send({ t: 'pair.sync', feature: 'remote', dir: 'in', on: remoteAllow });
      }
      return;
    }
    if (typeof m.t === 'string' && m.t.startsWith('remote.')) {
      if (!authed) return fail('bad_message', `"${m.t}" is not allowed before welcome`);
      if (!remoteAllow) return fail('bad_message', 'Remote is off on this computer');
      console.log(`REMOTE ${m.t}`);
      return send({ t: 'echo.remote', m });
    }

    fail('bad_message', `Unexpected "${m.t}"`);
  });
});
