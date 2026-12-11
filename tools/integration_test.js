// 端到端联调：起假主机（TLS+WSS），用真正的 C 客户端走完
// 配对 → 登录 → 遥控消息，并交叉核对两边的 SAS 码。
// 用法: node tools/integration_test.js
'use strict';

const { spawn, execFileSync } = require('child_process');
const path = require('path');

const root = path.resolve(__dirname, '..');
execFileSync('make', ['tools/it_client'], { cwd: root, stdio: 'inherit' });

const mock = spawn(process.execPath, [path.join(__dirname, 'mock_host.js'), '0'], { cwd: root });
let mockOut = '';
let fp = null, port = null, mockSas = null, started = false;

mock.stdout.on('data', (d) => {
  const text = d.toString();
  mockOut += text;
  for (const line of text.split('\n')) {
    if (line.startsWith('FP=')) fp = line.slice(3).trim();
    else if (line.startsWith('PORT=')) port = parseInt(line.slice(5), 10);
    else if (line.startsWith('SAS ')) mockSas = line.slice(4).trim();
  }
  if (!started && fp && port) {
    started = true;
    runClient();
  }
});
mock.stderr.on('data', (d) => process.stderr.write(d));

function runClient() {
  const client = spawn(path.join(__dirname, 'it_client'), ['127.0.0.1', String(port), fp], { cwd: root });
  let out = '';
  client.stdout.on('data', (d) => { out += d.toString(); });
  client.stderr.on('data', (d) => { out += d.toString(); });

  client.on('exit', (code) => {
    // 给假主机的 stdout 一点时间落盘
    setTimeout(() => {
      const clientSas = (out.match(/^SAS (\d{6})$/m) || [])[1] || null;
      const checks = [
        ['client exit 0', code === 0],
        ['INTEGRATION PASS', /INTEGRATION PASS/.test(out)],
        ['welcome received', /^WELCOME$/m.test(out)],
        ['remote.state off seen', /REMOTE_STATE .*"off":true/.test(out)],
        ['pair.sync remote requested', /"feature":"remote"/.test(mockOut)],
        ['mock turned remote on', /remote switch ON/.test(mockOut)],
        ['pair.sync ack seen', /PAIR_SYNC .*"on":true/.test(out)],
        ['remote.state allowed after enabling', /REMOTE_STATE .*"allowed":true/.test(out)],
        ['pong received', /^PONG/m.test(out)],
        ['SAS codes agree', !!clientSas && clientSas === mockSas],
        ...['remote.mm', 'remote.kd', 'remote.ku', 'remote.md', 'remote.mu', 'remote.wh']
          .map((t) => [`mock received ${t}`, mockOut.includes('REMOTE ' + t)]),
      ];
      let ok = true;
      for (const [name, good] of checks) {
        console.log(`${good ? 'ok' : 'FAIL'}: ${name}`);
        if (!good) ok = false;
      }
      if (!ok) console.log('--- client ---\n' + out + '\n--- mock ---\n' + mockOut);
      console.log(ok ? 'E2E PASS' : 'E2E FAIL');
      mock.kill('SIGTERM');
      process.exit(ok ? 0 : 1);
    }, 300);
  });
}

mock.on('exit', (code) => {
  if (!started) {
    console.error(`mock exited before listening (code ${code})`);
    process.exit(1);
  }
});

setTimeout(() => {
  console.error('E2E FAIL: timeout');
  mock.kill('SIGKILL');
  process.exit(1);
}, 40000).unref();
