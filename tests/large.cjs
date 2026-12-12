// node tests/large.cjs <本地服务可执行文件> <独立测试目录> [已有测试数据目录]
const {chromium}=require('playwright-core'), fs=require('fs'),path=require('path'),cp=require('child_process'), assert=require('assert/strict');
const exe=path.resolve(process.argv[2]),dir=path.resolve(process.argv[3]),file=path.join(dir,"transfer.bin");
const G=2**30, size=32*G, first=12*G, sha='97af759fc4597bc41706df77cbab318a57d935bacb262bd409e3ab767e07066f';
const data=process.argv[4]||fs.mkdtempSync(path.join(dir,"large-test-"));
const key=path.join(data,'test.txt');
if(!fs.existsSync(key)) fs.writeFileSync(key,require('crypto').randomBytes(20).toString("hex"),{flag:"wx"});
const password=fs.readFileSync(key,'utf8');
if(!fs.existsSync(file)) fs.truncateSync(fs.openSync(file,"wx"),size);
assert.equal(fs.statSync(file).size,size);
let browser,server,pg;
async function phase(second){
 server=cp.spawn(exe,['-listen','127.0.0.1:18444','-data',data,'-password-file',key],{windowsHide:true,stdio:'inherit'});
 console.log(data,new Date(),server.pid);
 browser=await chromium.launch({headless:true,channel:'chrome'});
 pg=await browser.newPage({ignoreHTTPSErrors:true});
 pg.on("pageerror",e=>console.error(e.message));
 pg.on('response',r=>{if(r.status()>=400&&r.status()!=401)console.error(r.status(),r.url())});
 await pg.addInitScript(split=>{
  const send=window.fetch.bind(window);
  window.sent=0;
  window.fetch=async (url,options)=>{
   if(options?.method==="PATCH"&&url.includes("/uploads/")){
    const off=Number(options.headers.get("Upload-Offset"));
    if(split&&off===split){window.cut=true;return new Promise(()=>{})}
    window.firstOffset??=off;
    window.sent+=options.body.size;
   }
   return send(url,options)
  }
 },second?0:first);
 await pg.goto('https://127.0.0.1:18444/'+(second?'#tasks':''));
 await pg.fill('#password',password);await pg.click('#login button');
 if(second){
  if(!await pg.locator('[data-act^="reselect:"]').first().isVisible())await pg.waitForSelector('[data-act^="reselect:"]');
  await pg.locator('[data-act^="reselect:"]').first().click()
 }else await pg.click('[data-act=addGame]');
 await pg.setInputFiles('#filePick',file);await pg.click('dialog button[type=submit]');
 for(let n=0;n<900;n++){
  await pg.waitForTimeout(2000);
  const state=await pg.evaluate(()=>({cut:window.cut,first:window.firstOffset,sent:window.sent,txt:document.querySelector('.job')?.innerText}));
  if(n%10===0)console.log(new Date().toISOString(),state.txt?.slice(0,90));
  if(state.txt?.includes('失败'))throw Error(state.txt);
  if(state.cut||state.txt?.includes('已完成')){
   if(state.cut)await pg.locator('[data-act^="pause:"]').first().click();
   let tasks=await (await pg.request.get('https://127.0.0.1:18444/api/v1/tasks')).json();
   let t=tasks[0];console.log('offset',t.offset,'first',state.first,'sent',state.sent,t.status,t.sha256);
   assert.equal(t.offset,second?size:first);assert.equal(state.first,second?first:0);assert.equal(state.sent,second?size-first:first);
   assert.equal(t.sha256,sha);
   if(second){assert.equal(t.status,'done');assert.equal(fs.statSync(path.join(data,'games',t.gameId)).size,size)}
   await browser.close();server.kill();await new Promise(r=>server.exitCode!=null||server.signalCode?r():server.once("exit",r));return;
  }
 }
 throw Error('timeout');
}
(async()=>{try{if(!process.argv[4])await phase(false);await phase(true);console.log("G1-01 PASS")}catch(e){console.error(e,await pg?.locator("body").innerText({timeout:3000}).catch(()=>''));process.exitCode=1}finally{await browser?.close();server?.kill()}})();
