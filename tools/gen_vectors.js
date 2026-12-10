// 用官方 TwinDesk 实现生成黄金向量，确保 C 端算法逐字节一致。
// 用法: node tools/gen_vectors.js <官方 shared/protocol.js 路径> > test/vectors.json
const fs = require('fs');
const P = require(process.argv[2]);

const fpHex = 'c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271';
const nw = '00112233445566778899aabbccddeeff';
const nm = 'ffeeddccbbaa99887766554433221100';

const out = {
  sha256: {
    empty: require('crypto').createHash('sha256').update('').digest('hex'),
    abc: require('crypto').createHash('sha256').update('abc').digest('hex'),
    // 长输入，跨块边界
    long: require('crypto').createHash('sha256').update('a'.repeat(1000)).digest('hex')
  },
  commit: P.commitOf(nw),
  sas: P.sasCode(fpHex, nw, nm),
  // 更多 SAS 组合
  sas_more: [
    P.sasCode('00'.repeat(32), 'aa'.repeat(16), 'bb'.repeat(16)),
    P.sasCode('ff'.repeat(32), '01'.repeat(16), 'fe'.repeat(16))
  ],
  nonce_example: nm
};
process.stdout.write(JSON.stringify(out, null, 2) + '\n');
