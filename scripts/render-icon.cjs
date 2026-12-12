'use strict';
// 复用 Web 端矢量标志。普通 NRO 构建直接使用 client/icon.jpg，无需运行本脚本。
// 如需更新图标，使用网页测试所用的 playwright-core 和 Chrome 运行 node scripts/render-icon.cjs。
const fs = require('node:fs');
const path = require('node:path');
const {chromium} = require('playwright-core');

async function render() {
  const svg = fs.readFileSync(path.join(__dirname, '../web/vault.svg'), 'utf8');
  const browser = await chromium.launch({channel: process.env.SV_BROWSER || 'chrome', headless: true});
  try {
    const page = await browser.newPage({offline: true});
    const jpeg = await page.evaluate(async source => {
      const logo = new Image();
      logo.src = 'data:image/svg+xml;charset=utf-8,'+encodeURIComponent(source);
      await logo.decode();
      const high = document.createElement('canvas');
      high.width = high.height = 1024;
      const ctx = high.getContext('2d', {alpha: false});
      ctx.scale(4,4);
      const bg = ctx.createRadialGradient(86,46,0,86,46,240);
      bg.addColorStop(0,'#19334a');
      bg.addColorStop(1,'#08121e');
      ctx.fillStyle = bg;
      ctx.fillRect(0,0,256,256);
      // 36 × 36 画布中的图形边界为 (3,1) — (33,32)，按图形中心对齐。
      ctx.drawImage(logo,16,25,224,224);
      const tile = document.createElement('canvas');
      tile.width = tile.height = 256;
      const out = tile.getContext('2d', {alpha:false});
      out.imageSmoothingQuality = 'high';
      out.drawImage(high,0,0,256,256);
      return tile.toDataURL('image/jpeg',0.96).split(',')[1];
    }, svg);
    const bytes = Buffer.from(jpeg,'base64');
    // SOF0，8 位精度，256 × 256，3 个颜色分量。
    if (bytes.readUInt16BE(0)!==0xffd8 || bytes.readUInt16BE(bytes.length-2)!==0xffd9 ||
        !bytes.includes(Buffer.from('ffc00011080100010003','hex')) || bytes.length > 0x20000)
      throw Error('不是符合预期的基线 JPEG');
    const dest = path.join(__dirname,'../client/icon.jpg');
    fs.writeFileSync(dest,bytes);
    console.log('基线 JPEG · 256 × 256 · 8 位 · 三通道 ·',bytes.length,'字节');
  } finally { await browser.close(); }
}
render().catch(error=>{console.error(error); process.exitCode=1;});
