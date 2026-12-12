'use strict';
// 仅使用独立本机服务和临时目录。自签名证书例外只在此处的浏览器上下文生效。
// node tests/web-e2e.cjs <服务二进制文件> [脱敏截图目录]
const {chromium} = require('playwright-core');
const {spawn} = require('node:child_process');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const net = require('node:net');
const os = require('node:os');
const {once} = require('node:events');
const {crc32,zstdCompressSync} = require('node:zlib');
const assert = require('node:assert/strict');
const server = fs.realpathSync(process.argv[2]);
const screenshots = process.argv[3] ? path.resolve(process.argv[3]) : null;
if (screenshots) fs.mkdirSync(screenshots,{recursive:true});
const fixture = path.resolve(__dirname,'../docs/fixtures/save-v1-test.zip');
const temp = fs.mkdtempSync(path.join(os.tmpdir(),'sv-web-e2e-'));
const pwFile = path.join(temp,'initial');
const pass = crypto.randomBytes(20).toString('base64url');
fs.writeFileSync(pwFile, pass, {mode:0o600});
const hash = b => crypto.createHash('sha256').update(b).digest('hex');
const info = (...args) => console.log('[Web]',...args);
const MiB = 1024 ** 2;
let instance, browser, origin, page;
const errors = [];

// 生成一个只含普通存档文件的外部 ZIP，独立于待测服务器的 ZIP 实现。
function externalZip(name,body) {
  const file = Buffer.from(name), data = Buffer.from(body);
  const local = Buffer.alloc(30), central = Buffer.alloc(46), end = Buffer.alloc(22);
  local.writeUInt32LE(0x04034b50,0);
  local.writeUInt16LE(20,4);
  local.writeUInt16LE(0x800,6);
  local.writeUInt32LE(crc32(data),14);
  local.writeUInt32LE(data.length,18);
  local.writeUInt32LE(data.length,22);
  local.writeUInt16LE(file.length,26);
  central.writeUInt32LE(0x02014b50,0);
  central.writeUInt16LE(20,4);
  local.copy(central,6,4);
  end.writeUInt32LE(0x06054b50,0);
  end.writeUInt16LE(1,8);
  end.writeUInt16LE(1,10);
  end.writeUInt32LE(central.length + file.length,12);
  end.writeUInt32LE(local.length + file.length + data.length,16);
  return Buffer.concat([local,file,data,central,file,end]);
}
// 仅测试网页上架与下架。所有内容均为固定填充，无法在主机安装或启动。
function syntheticContainer(compressed=false) {
  const files = [];
  const title = compressed ? '010000000000B000' : '010000000000F000';
  let xml = `<ContentMeta><Type>Application</Type><Id>0x${title}</Id><Version>5</Version>`;
  for (const [i,type] of ['Meta','Program','Control'].entries()) {
    const solid = compressed && type === 'Program';
    const data = Buffer.alloc(solid?32768:4096,i);
    const digest = hash(data), id = digest.slice(0,32);
    xml += `<Content><Id>${id}</Id><Type>${type}</Type><Size>${data.length}</Size><Hash>${digest}</Hash></Content>`;
    if (solid) {
      const sections = Buffer.alloc(80);
      sections.write('NCZSECTN');
      sections.writeBigUInt64LE(1n,8);
      sections.writeBigUInt64LE(16384n,16);
      sections.writeBigUInt64LE(16384n,24);
      sections.writeBigUInt64LE(1n,32);
      files.push([id+'.ncz',Buffer.concat([data.subarray(0,16384),sections,zstdCompressSync(data.subarray(16384))])]);
    } else files.push([id+(i ? '.nca' : '.cnmt.nca'),data]);
  }
  files.push(['sample.cnmt.xml',Buffer.from(xml+'</ContentMeta>')]);
  const table = Buffer.alloc(16+files.length*24);
  table.write('PFS0');
  table.writeUInt32LE(files.length,4);
  let strings = '', offset = 0;
  for (const [index,[name,body]] of files.entries()) {
    const at = 16+24*index;
    table.writeBigUInt64LE(BigInt(offset),at);
    table.writeBigUInt64LE(BigInt(body.length),at+8);
    table.writeUInt32LE(strings.length,at+16);
    strings += name+'\0';
    offset += body.length;
  }
  table.writeUInt32LE(strings.length,8);
  return Buffer.concat([table,Buffer.from(strings),...files.map(([,body])=>body)]);
}
async function start(webSSO=false) {
  if (!origin) {
    const probe = net.createServer();
    probe.listen(0,'127.0.0.1');
    await once(probe,'listening');
    origin = 'https://127.0.0.1:'+probe.address().port;
    await new Promise(resolve=>probe.close(resolve));
  }
  const env = {...process.env};
  for (const key of Object.keys(env)) if (key.startsWith('SSO_')) delete env[key];
  if (webSSO) {
    // Unavailable issuer on this isolated listener. Never contact an external service.
    Object.assign(env, {
      SSO_ISSUER: origin+'/no-provider', SSO_CLIENT_ID: 'vault-test',
      SSO_CLIENT_SECRET: crypto.randomBytes(24).toString('hex'),
      SSO_REDIRECT_URI: origin+'/sso/callback', SSO_SUBJECT: 'fixture-owner',
    });
  }
  instance = spawn(server,[
    '-data',path.join(temp,'data'),'-listen',new URL(origin).host,'-password-file',pwFile,
  ],{env,windowsHide:true,stdio:['ignore','ignore','pipe']});
  const ready = new Promise((resolve,reject)=>{
    instance.once('error',reject);
    instance.stderr.on('data',buf=>{
      if (buf.toString().includes('SHA256')) resolve();
    });
    instance.once('exit',code=>reject(Error('隔离服务退出，状态码 '+code)));
  });
  await ready;
}
async function stop() {
  if (!instance || instance.exitCode !== null || instance.signalCode) return;
  const done = once(instance,'exit');
  instance.kill('SIGKILL');
  await done;
}
const $ = selector => page.locator(selector);
const act = label => $(`[data-act="${label}"]`).first().click();
const byAct = name => $(`[data-act^="${name}:"]`).first();
const show = selector => $(selector).first().waitFor({state:'visible'});
const gone = selector => $(selector).first().waitFor({state:'hidden'});
const submit = () => $('dialog [type=submit]').click();
const next = async()=>{await submit(); await gone('dialog');};
const api = async path => {
  const r = await page.request.get(origin+'/api/v1/'+path);
  assert.equal(r.status(),200);
  return r.json();
};
async function shot(name) {
  if (!screenshots) return;
  await gone('#notice.show');
  await page.screenshot({path:path.join(screenshots,'web-'+name+'.png'),animations:'disabled'});
}
async function login(password=pass) {
  await $('#password').fill(password);
  await $('#login button').click();
}
async function importArchive(archive, note, title, id) {
  await act('addSave');
  await $('#filePick').setInputFiles(archive);
  await submit();
  await show('#profileId');
  if (id) await $('#titleId').fill(id);
  else {
    assert.equal(await $('#titleId').inputValue(),'010000000000F000');
    assert.match(await $('.previewTree').innerText(),/进度\.dat/);
    assert.match(await $('.previewTree').innerText(),/extra\//);
  }
  await $('#profileId').selectOption({index:1});
  await $('#title').fill(title);
  await $('#note').fill(note);
  await next();
}
async function upload(file,task=false) {
  if (!task) await act('addGame');
  else await byAct('reselect').click();
  await $('#filePick').setInputFiles(file);
  await next();
}
async function auditChecks(task,uploadId) {
  // 通过真实 HEAD 请求将原任务推到最近 300 条以外。所有请求仅使用本次隔离服务和合成记录。
  for (let i=0;i<305;i++) {
    const r = await page.request.head(origin+'/api/v1/uploads/'+uploadId);
    assert.equal(r.status(),200);
    await r.dispose();
  }
  const recent = await api('logs');
  assert.equal(recent.length,300);
  assert.equal(recent.some(l=>l.action.includes(task)),false);
  // 状态时效由服务端判定，不修改客户端或服务器的系统时钟。
  const deadline=Date.now()+35000;
  for (;;) {
    const job = (await api('tasks')).find(t=>t.id===task);
    assert.equal(job.status,'active');
    assert.equal(job.offset,1024);
    if (job.stale) break;
    assert.ok(Date.now()<deadline,'设备下载没有进入待更新状态');
    await page.waitForTimeout(750);
  }
  await act('go:tasks');
  const row = $('#jobs .job').filter({hasText:task});
  await row.getByText('状态待更新',{exact:true}).waitFor();
  assert.doesNotMatch(await row.innerText(),/\/秒/);
  await act('taskLog:'+task);
  await show('#logRows tbody');
  assert.equal(await $('#logSearch').inputValue(),task);
  assert.equal(await $('#logRows tbody tr').count(),1);
  assert.match(await $('#logRows').innerText(),/download active/);
  assert.equal(await $('[data-act=nextLogs]').isDisabled(),true);
  await $('#logSearch').fill('HEAD uploads/');
  await page.waitForFunction(()=>document.querySelectorAll('#logRows tbody tr').length===50);
  const ids=()=>$('#logRows td:last-child').allTextContents();
  const page1 = await ids();
  assert.equal(new Set(page1).size,50);
  await act('nextLogs');
  await page.getByText(/第 2 页 · 本页 50 条/).waitFor();
  assert.equal(new Set([...page1,...await ids()]).size,100);
  await act('prevLogs');
  await page.getByText(/第 1 页 · 本页 50 条/).waitFor();
  assert.deepEqual(await ids(),page1);
  await $('#logSearch').fill('%_');
  await page.getByText('没有匹配的日志').waitFor();
  await $('#logSearch').fill('unpublished-test');
  await $('#logSearch').fill(task.toUpperCase());
  await show('#logRows tbody');
  assert.ok((await $('#logRows tbody').textContent()).includes(task));
  await page.setViewportSize({width:390,height:844});
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true);
  assert.equal(await $('#logRows').evaluate(el=>el.scrollWidth<=el.clientWidth),true);
  if (screenshots) await $('#auditPanel').screenshot({path:path.join(screenshots,'web-audit-mobile.png')});
  await page.setViewportSize({width:1440,height:900});
  await $('#logSearch').fill('');
  await page.waitForFunction(()=>document.querySelectorAll('#logRows tbody tr').length===50);
  if (screenshots) await $('#auditPanel').screenshot({path:path.join(screenshots,'web-audit.png')});
  info('OPS-03 设备下载状态待更新、旧任务检索、稳定翻页、字面搜索和移动布局通过');
}
async function run() {
  await start();
  browser = await chromium.launch({channel:process.env.SV_BROWSER || 'chrome',headless:true});
  info('浏览器',browser.version());
  const context = await browser.newContext({ignoreHTTPSErrors:true,acceptDownloads:true,viewport:{width:1440,height:900}});
  page = await context.newPage();
  page.setDefaultTimeout(12000);
  page.on('pageerror',e=>errors.push(e.message));
  page.on('console',m=>{
    if (m.type()==='error' && /Content Security Policy|Uncaught|Refused to/.test(m.text())) errors.push(m.text());
  });
  await page.goto(origin,{waitUntil:'networkidle'});
  await show('#login');
  assert.equal(await $('#login a[href="/sso/login"]').count(),0,'独立部署时应隐藏统一登录');
  await shot('login');
  await login('wrong-password');
  await page.getByText('管理员密码不正确').waitFor();
  await login();
  await show('.metrics');
  await shot('empty');
  await act('addSave');
  await show('#modalTitle');
  assert.match(await $('#modalTitle').innerText(),/先创建/);
  await act('close');
  await act('go:devices');
  await act('newPlayer');
  await $('#name').fill('测试玩家甲');
  await next();
  const [p] = await api('profiles');
  assert.equal(p.name,'测试玩家甲');
  info('登录、错误密码、创建玩家通过');
  await act('pair');
  const code = await $('.code').textContent();
  assert.match(code,/^\d{6}$/);
  const pair = await page.request.post(origin+'/api/v1/devices/pair',{data:{code,name:'模拟设备 A'}});
  assert.equal(pair.status(),200);
  const d = await pair.json();
  const task = crypto.randomBytes(16).toString('hex');
  const posted = await page.request.put(origin+'/api/v1/device-tasks/'+task,{
    headers:{Authorization:'Bearer '+d.token},
    data:{kind:'download',name:'合成下载',status:'active',size:8192,offset:1024,speed:2048},
  });
  assert.equal(posted.status(),200);
  await next();
  await act('access:'+p.id);
  await byAct('allow').click();
  await submit();
  await show('[data-act^="deny:"]');
  assert.deepEqual((await api('profiles'))[0].deviceIds,[d.id]);
  await byAct('deny').click();
  await submit();
  await show('[data-act^="allow:"]');
  assert.deepEqual((await api('profiles'))[0].deviceIds,[]);
  await act('close');
  await act('renameDevice:'+d.id);
  await $('#name').fill('模拟设备 甲');
  await next();
  await act('revoke:'+d.id);
  await next();
  assert.equal((await api('devices'))[0].revoked,true);
  info('配对码、模拟设备授权、解除、改名和撤销通过');
  await act('go:saves');
  await importArchive(fixture,'初次备份','合成存档');
  await importArchive(fixture,'中文测试','合成存档');
  const [two,one] = await api('saves');
  assert.equal(two.version,2);
  assert.equal(one.version,1);
  assert.notEqual(one.id,two.id);
  await stop();
  await start();
  await page.reload();
  await show('#saveRows tbody');
  const download = page.waitForEvent('download');
  await $('a[aria-label="下载 v1 存档 ZIP"]').click();
  const file = await download;
  assert.equal(await file.failure(),null);
  const original = fs.readFileSync(fixture);
  assert.deepEqual(fs.readFileSync(await file.path()),original);
  assert.equal(one.archiveSha256,hash(original));
  info('M0-02 通过，重启新进程后 v1 完全一致',one.archiveSha256);
  await importArchive({name:file.suggestedFilename(),mimeType:'application/zip',buffer:fs.readFileSync(await file.path())},
    '从网页下载后重新导入','合成存档');
  await importArchive({name:'用户导入.zip',mimeType:'application/zip',buffer:externalZip('slot/进度.dat','外部 ZIP 联调')},
    '外部文件','外部存档','010000000000F001');
  const records = await api('saves');
  assert.equal(records[0].external,true);
  assert.equal(records[1].version,3);
  await act('addSave');
  await $('#filePick').setInputFiles({name:'非法路径.zip',mimeType:'application/zip',buffer:externalZip('../escape','blocked')});
  await submit();
  await show('dialog .error:not(:empty)');
  await act('close');
  assert.equal((await api('saves')).length,4);
  await act('editNote:'+two.id);
  await $('#note').fill('<b>备注字符测试</b>');
  await next();
  assert.equal(await $('#saveRows small b').count(),0);
  assert.match(await $('#saveRows').innerText(),/<b>备注字符测试<\/b>/);
  await act('editNote:'+two.id);
  await $('#note').fill('中文备注');
  await next();
  await act('favorite:'+two.id);
  await show('[aria-label=取消收藏]');
  await act('trash:'+two.id);
  await gone('dialog');
  assert.equal((await api('saves')).find(s=>s.id===two.id).deleted,false);
  await act('favorite:'+two.id);
  await gone('[aria-label=取消收藏]');
  await act('trash:'+two.id);
  await next();
  await act('trashView');
  await act('recover:'+two.id);
  await gone('[data-act^="recover:"]');
  await act('trashView');
  await $('#query').fill('F001');
  assert.equal(await $('#saveRows tbody tr').count(),1);
  await $('#query').fill('');
  await act('history:'+one.id);
  assert.equal(await $('.version').count(),3);
  await act('close');
  await shot('saves');
  info('外部 ZIP、损坏拦截、下载再导入、备注、收藏保护、回收站、搜索和历史通过');

  const sample = Buffer.alloc(17*MiB+13,0x4a);
  const good = path.join(temp,'联调.bin');
  const wrong = path.join(temp,'wrong','联调.bin');
  fs.mkdirSync(path.dirname(wrong));
  fs.writeFileSync(good,sample);
  sample[MiB*12]++;
  fs.writeFileSync(wrong,sample);
  sample[MiB*12]--;
  const sha = hash(sample);
  let held;
  const firstChunk = new Promise(resolve=>held=resolve);
  let release;
  const latch = new Promise(resolve=>release=resolve);
  let block = true;
  const offsets = [];
  await page.route('**/api/v1/uploads/*',async route=>{
    const r = route.request();
    if (r.method()==='PATCH') {
      const offset = Number(r.headers()['upload-offset']);
      if (block && offset===8*MiB) {
        held();
        await latch;
        return route.abort('internetdisconnected').catch(()=>{});
      }
      offsets.push(offset);
    }
    return route.continue();
  });
  await act('go:games');
  await upload(good);
  await Promise.race([firstChunk,page.waitForTimeout(10000).then(()=>{throw Error('未取得第一块确认');})]);
  await context.setOffline(true);
  release();
  await page.getByText(/正在核对服务器进度/).waitFor();
  await byAct('pause').click();
  await show('[data-act^="resume:"]');
  await context.setOffline(false);
  block = false;
  assert.equal((await api('tasks'))[0].offset,8*MiB);
  await shot('paused');
  await stop();
  await start();
  await page.reload();
  await show('[data-act^="reselect:"]');
  await upload(wrong,true);
  await page.getByText(/内容与原文件不同/).first().waitFor();
  assert.equal((await api('tasks'))[0].offset,8*MiB);
  await upload(good,true);
  await show('[data-act^="game:"]');
  assert.deepEqual(offsets,[0,8*MiB,16*MiB]);
  const [g] = await api('games');
  assert.equal(g.sha256,sha);
  assert.equal(g.verified,false);
  assert.equal(g.published,false);
  info('上传中断、重启后拒绝同名同大小错误文件、正确续传通过',offsets,sha);

  await byAct('game').click();
  assert.equal(await page.getByRole('button',{name:'确认上架'}).count(),0);
  await byAct('editGame').click();
  await $('#title').fill('传输校验样本');
  await $('#titleId').fill('010000000000F002');
  await $('#version').fill('1.0.0');
  await page.evaluate(async()=>{
    const canvas = document.createElement('canvas');
    canvas.width = 2560; canvas.height = 1440;
    const ctx = canvas.getContext('2d');
    ctx.fillStyle='#087b67';ctx.fillRect(0,0,canvas.width,canvas.height);
    const source = await new Promise(resolve=>canvas.toBlob(resolve,'image/png'));
    const transfer = new DataTransfer();
    transfer.items.add(new File([source],'cover.png',{type:'image/png'}));
    document.querySelector('#filePick').files=transfer.files;
    document.querySelector('#filePick').dispatchEvent(new Event('change',{bubbles:true}));
  });
  await next();
  const [edited] = await api('games');
  assert.equal(edited.title,'传输校验样本');
  assert.ok(edited.cover);
  await act('go:games');
  await show('.gameCard img');
  await page.waitForFunction(()=>document.querySelector('.gameCard img')?.naturalWidth===1280);
  assert.equal(await $('.gameCard img').first().evaluate(el=>el.naturalHeight),720);
  info('PNG 封面 2560×1440 等比缩至 1280×720 通过');
  await page.unroute('**/api/v1/uploads/*');
  const synthetic = syntheticContainer();
  let committed = 0;
  await page.route('**/api/v1/uploads/*', async route=>{
    if (route.request().method() !== 'PATCH') return route.continue();
    // 服务端完整收到分段后模拟浏览器与响应之间的网络中断。
    const response = await route.fetch();
    if (response.status()===200) committed++;
    await route.abort('internetdisconnected');
  });
  await upload({name:'隔离测试.nsp',mimeType:'application/octet-stream',buffer:synthetic});
  await page.waitForFunction(()=>document.querySelector('#jobs .job')?.innerText.includes('隔离测试.nsp') &&
    document.querySelector('#jobs .job')?.innerText.includes('已完成'));
  await page.unroute('**/api/v1/uploads/*');
  assert.equal(committed,1);
  const [ready] = await api('games');
  assert.equal(ready.verified,true);
  assert.equal(ready.sha256,hash(synthetic));
  await act('go:games');
  await act('game:'+ready.id);
  await next();
  assert.equal((await api('games'))[0].published,true);
  await act('game:'+ready.id);
  await next();
  assert.equal((await api('games'))[0].published,false);
  info('响应丢失后自动续传、合成 PFS0 容器仅网页上架与下架通过');
  let releaseCancel;
  const canceled = new Promise(resolve=>releaseCancel=resolve);
  await page.route('**/api/v1/uploads/*',async route=>{
    if (route.request().method() !== 'PATCH') return route.continue();
    await canceled;
    await route.abort('aborted').catch(()=>{});
  });
  await act('addGame');
  await show('dialog .drop');
  await page.evaluate(()=>{
    const transfer = new DataTransfer();
    transfer.items.add(new File(['cancel-test'],'取消测试.bin'));
    document.querySelector('dialog .drop').dispatchEvent(new DragEvent('drop',{bubbles:true,dataTransfer:transfer}));
  });
  assert.match(await $('#picked').innerText(),/取消测试.bin/);
  await next();
  await show('[data-act^="cancel:"]:not([data-act^="cancel:local-"])');
  await byAct('cancel').click();
  releaseCancel();
  await next();
  assert.equal((await api('tasks'))[0].status,'canceled');
  await page.unroute('**/api/v1/uploads/*');
  info('网页拖放、取消未完成上传通过');
  const retryFile = {name:'分块故障.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(12345,0x42)};
  await page.route('**/api/v1/uploads/*',route=>{
    if (route.request().method() !== 'PATCH') return route.continue();
    // 故障注入只作用于当前隔离服务的合成样本。保持大小不变，改变一个字节。
    const broken = Buffer.from(retryFile.buffer);
    broken[1]++;
    return route.continue({postData:broken});
  });
  await upload(retryFile);
  await show('[data-act^="reselect:"]');
  await page.unroute('**/api/v1/uploads/*');
  const bad = (await api('tasks'))[0];
  assert.equal(bad.status,'failed');
  assert.equal((await api('games')).length,2);
  await upload(retryFile,true);
  await show('[data-act="game:'+bad.id+'"]');
  assert.equal((await api('games'))[0].sha256,hash(retryFile.buffer));
  info('单字节传输错误被服务器拦截，原任务重试成功');
  const compressed = syntheticContainer(true);
  await upload({name:'压缩测试.nsz',mimeType:'application/octet-stream',buffer:compressed});
  await page.waitForFunction(()=>document.querySelector('#jobs .job')?.innerText.includes('压缩测试.nsz') &&
    document.querySelector('#jobs .job')?.innerText.includes('已完成'));
  const [nsz] = await api('games');
  assert.equal(nsz.format,'NSZ');
  assert.equal(nsz.verified,true);
  assert.equal(nsz.sha256,hash(compressed));
  await act('game:'+nsz.id);
  assert.match(await $('.modalBody').innerText(),/\.cnmt\.xml/);
  await next();
  assert.equal((await api('games'))[0].published,true);
  await act('game:'+nsz.id);
  await next();
  info('合成 NSZ 整流压缩样本上传、摘要、上架和下架通过',nsz.sha256);
  await act('go:home');
  await show('.recent');
  await page.waitForTimeout(150);
  await page.getByText(/尚无服务器备份记录/).waitFor();
  // 单独验证备份记录提醒，不生成或声称生成正常服务器备份。
  fs.writeFileSync(path.join(temp,'data','last-backup.txt'),new Date().toISOString());
  await act('refresh');
  await page.getByText(/尚无服务器备份记录/).waitFor({state:'hidden'});
  await shot('overview');
  await page.setViewportSize({width:390,height:844});
  await shot('mobile');
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true);
  await page.setViewportSize({width:1440,height:900});
  await auditChecks(task,nsz.id);
  await act('configure');
  await $('#name').fill('家庭服务器');
  await $('#days').fill('14');
  await $('#reserve').fill('1048576');
  await next();
  assert.equal((await api('settings')).backupDays,14);
  if ((await api('settings')).freeBytes < 1024**4) {
    await act('go:games');
    await act('addGame');
    await $('#filePick').setInputFiles(good);
    await submit();
    await page.locator('dialog .error').filter({hasText:'空间不足'}).waitFor();
    await act('close');
    assert.equal((await api('games')).length,4);
    await act('go:settings');
    info('网页在容量不足时拦截新上传通过');
  }
  const newPassword = String(crypto.randomInt(100000000)).padStart(8, '0');
  await act('password');
  await $('#password').fill(pass);
  await $('#newPassword').fill(newPassword);
  await $('#repeatPassword').fill(newPassword);
  await submit();
  await show('#login');
  assert.equal((await page.request.get(origin+'/api/v1/settings')).status(),401);
  await login(newPassword);
  await show('#logRows tbody');
  await act('logout');
  await show('#login');
  assert.equal((await page.request.get(origin+'/api/v1/games')).status(),401);
  await stop();
  await start(true);
  await page.setViewportSize({width:390,height:844});
  await page.goto(origin);
  await $('#login a[href="/sso/login"]').click();
  await page.getByText(/统一登录未完成/).waitFor();
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true);
  await login(newPassword);
  await show('.metrics');
  await page.goto(origin+'/sso/login');
  await show('.metrics');
  await act('logout');
  await show('#login');
  info('独立部署隐藏统一登录，启用后可从认证失败退回本地密码并复用会话');
  assert.deepEqual(errors,[]);
  info('未验证包上架拦截、封面、元数据、移动布局、设置、日志、改密和退出通过');
}
run().catch(async error=>{
  console.error(error.message);
  if (errors.length) console.error(errors);
  if (page && !page.isClosed()) {
    const alert = await page.locator('[role=alert]').allTextContents();
    console.error('界面提示',alert.filter(Boolean));
    const notice = await page.locator('#notice').allTextContents();
    console.error('最近通知',notice.filter(Boolean));
    console.error('传输状态',await page.locator('#jobs').allTextContents());
  }
  process.exitCode=1;
}).finally(async()=>{
  await browser?.close();
  await stop();
  if (path.dirname(temp)===path.resolve(os.tmpdir()) && path.basename(temp).startsWith('sv-web-e2e-'))
    fs.rmSync(temp,{recursive:true,force:true,maxRetries:3});
});
