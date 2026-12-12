'use strict';
const {chromium}=require('playwright-core');
const {pathToFileURL}=require('node:url');
const path=require('node:path');
const fs=require('node:fs');
const assert=require('node:assert/strict');
(async()=>{
 const browser=await chromium.launch({channel:process.env.SV_BROWSER || 'chrome',headless:true});
 try{
  const filename=path.resolve(__dirname,'../docs/开始使用.html');
  for(const [width,height] of [[1440,900],[390,844]]){
   const page=await browser.newPage({viewport:{width,height}});
   const failures=[];
   page.on('pageerror',e=>failures.push(e.message));
   await page.goto(pathToFileURL(filename).href);
   assert.equal(await page.locator('a.primary').getAttribute('href'),'#login');
   for(const href of await page.locator('a[href$=".md"]').evaluateAll(links=>links.map(link=>link.getAttribute('href')))){
    assert(fs.statSync(path.resolve(path.dirname(filename),href)).isFile());
   }
   await page.locator('a[href="#help"]').click();
   await page.locator('summary').first().click();
   assert(await page.locator('details[open] p').first().isVisible());
   assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
   assert.deepEqual(failures,[]);
   if(process.argv[2])await page.screenshot({path:path.resolve(process.argv[2],'guide-'+width+'.png'),fullPage:true});
   console.log('OK quick guide',width,height);
   await page.close();
  }
 }finally{await browser.close()}
})().catch(e=>{console.error(e);process.exitCode=1});
