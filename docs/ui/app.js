'use strict';
const $ = (q, node = document) => node.querySelector(q);
const root = $('#screen'), modal = $('#modal'), notice = $('#notice');
const names = ['小林','阿遥'];
const platforms = ['客厅 Switch','掌机 Switch','网页上传'];
const nav = ['存档管理','游戏库','传输任务','设置'];
const pages = ['概览','存档库','游戏库','传输任务','设备与玩家','设置'];
const navIcons = ['grid','save','pad','swap','devices','settings'];
const games = [
  ['逐风之境','1.2.0',14.2,24.6,['初次启程','离开白港','进城前','解锁天空岛','风之神殿前']],
  ['赤影武士','1.0.3',9.6,16.3,['竹林','初遇剑客','决战前夕']],
  ['霓虹疾驰','2.1.0',7.3,8.5,['赛季开幕','解锁夜赛','城市联赛','冠军挑战']],
  ['猫咪田园','1.5.1',3.8,5.2,['春天第一天','小屋扩建']],
  ['深海回响','1.0.0',5.4,12.8,[]],
  ['流沙遗迹','1.1.0',11.6,0,[]]
];
const esc = val => String(val).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const idFor = i => '0100A8620D' + String(i+1).padStart(3,'0') + '000';
const stamp = () => '今天 '+new Date().toTimeString().slice(0,5);
const gb = n => +n.toFixed(2)+' GB';
const health = (label,style='') => `<span class="pill ${style}">${label}</span>`;
const btn = (act,label,cl='',ico='',attr='') => `<button data-act="${act}" class="${cl}" ${attr}>${ico?icon(ico):''}${label}</button>`;
const tool = (act,ico,label,cl='') => btn(act,'','iconBtn '+cl,ico,`title="${label}" aria-label="${label}"`);
const avatar = (p=0) => `<span class="avatar p${p}">${p?'遥':'林'}</span>`;
const art = (i,cl='') => `<span aria-hidden="true" class="art ${cl} tile${i%6}" style="--col:${i%2};--row:${Math.floor((i%6)/2)}"></span>`;
const empty = t => `<div class="empty">${icon('info')}${t}</div>`;
function initial(){
  const catalog=games.map(([title,version,size,mb,notes],i)=>({
    title,version,size,mb,installed:i<5,published:true,restored:{},undo:{},
    saves:[notes.map((note,j)=>({v:j+1,note,from:j===2?2:0,fav:j===2,
      time:j===notes.length-1?['今天 18:32','今天 15:20','昨天 22:46','12-10 17:52'][i]:'12-0'+(j+4)+' 16:24',seq:j===notes.length-1?100-i:10+j})).reverse(),
      i===0||i===3?[{v:1,note:'新的旅程',from:1,time:'12-09 14:21',seq:70-i}]:[]]
  }));
  return {catalog,player:0,ip:'192.168.1.20',port:'8443',device:platforms[0],paired:true,second:true,
    space:86.4,order:101,code:'',expiry:0,logged:true,sort:false,
    tasks:[{title:'星轨远征',file:'星轨远征.nsp',progress:38,size:12,phase:'stopped',kind:'up',art:4},
           {title:'逐风之境',progress:100,size:0.0246,phase:'done',kind:'save',art:0}]};
}
// 演示状态仅留在当前标签页。浏览器禁止本地存储时仍可在内存中预览。
const sessionKey='switch-vault-demo-v1';
function restoreSession(){
  try{
    const saved=JSON.parse(sessionStorage.getItem(sessionKey));
    if(saved?.catalog?.length>=games.length&&Array.isArray(saved.tasks)){
      for(const t of saved.tasks){
        if(t.kind==='up'&&['active','paused'].includes(t.phase))t.phase='stopped';
        if(t.kind==='down'&&t.phase==='active')t.phase='paused';
      }
      return saved;
    }
  }catch{}
  return initial();
}
let data=restoreSession(), mode=['#web','#login'].includes(location.hash)?'web':'switch';
window.addEventListener('pagehide',()=>{
  try{sessionStorage.setItem(sessionKey,JSON.stringify({...data,code:'',expiry:0}));}catch{}
});
if(location.hash==='#login') data.logged=false;
let view=0, page=0, current=0, query='', filter='all', owner='all', sortSource='all';
let toastTimer, holdTimer, releaseKey, pendingFile, busy=false;
const library=()=>data.catalog;
const saves=(i,p=data.player)=>library()[i].saves[p].filter(s=>!s.deleted);
const getSave=(i,p,v)=>library()[i].saves[p].find(s=>s.v===v);
function addSave(i,p,note,from){
  const list=library()[i].saves[p],v=(list[0]?.v||0)+1;
  list.unshift({v,from,note:note||'手动备份',seq:data.order++,time:stamp()});
  return v;
}
function toast(t){
  clearTimeout(toastTimer); notice.textContent=t;notice.classList.add('show');
  toastTimer=setTimeout(()=>notice.classList.remove('show'),3000);
}
function setMode(next){
  mode=next; history.replaceState(null,'','#'+(mode==='web'&&!data.logged?'login':mode));
  query=''; filter=owner=sortSource='all'; render();
}
function render(){
  const sw=mode==='switch';
  for(const [which,label,ico] of [['switch','Switch 客户端','pad'],['web','Web 管理端','monitor']]){
    const button=$('[data-act="mode:'+which+'"]');
    button.innerHTML=icon(ico,18)+label;button.setAttribute('aria-pressed',mode===which);
  }
  $('[data-act="reset"]').innerHTML=icon('reset',18)+'<span>重置</span>';
  $('[data-act="full"]').innerHTML=icon('expand',19)+'<span>全屏</span>';
  $('#tip').textContent=sw?'方向键选择游戏 · Q / E 切换页面 · Enter 确认 · Esc 返回':data.logged?'网页管理端 · 点击账户可体验登录':'网页管理端 · 演示密码 vault';
  root.className=sw?'console':'web';
  document.body.classList.toggle('webMode',!sw);
  document.title='Switch Vault · '+(sw?nav[view]:data.logged?pages[page]:'管理员登录');
  root.innerHTML=sw?consoleUI():webUI();
  if(sw&&view===0){
    const card=$('.chosen'),rail=$('.rail');
    if(card&&rail)rail.scrollLeft=card.offsetLeft-(rail.clientWidth-card.offsetWidth)/2;
  }
  if(!sw && page===1 && data.logged) fillSaveList();
}
function connected(){
  return data.paired?'服务器已连接':'未连接服务器';
}
function consoleUI(){
  const count=data.tasks.filter(t=>t.kind==='down' && t.phase!=='done').length;
  return `${view===0?art(current,'scene')+'<div class="shade"></div>':''}
    <header class="consoleBar">
      ${btn('players',avatar(data.player)+names[data.player]+icon('down',16),'player')}
      <nav class="appTabs">${btn('prev','L','bumper')}
       ${nav.map((n,i)=>btn('view:'+i,n+(i===2&&count?'<sup>'+count+'</sup>':''),i===view?'active':'')).join('')}
       ${btn('next','R','bumper')}</nav>
      <aside class="indicators"><time>${new Date().toTimeString().slice(0,5)}</time>${icon('wifi',22)}${icon('battery',26)}</aside>
    </header>
    ${[saveHome,consoleLibrary,consoleTasks,consoleSettings][view]()}
    <footer class="keys">
      ${btn('view:3','<i class="dot"></i>'+connected()+(data.paired?' <span class="serverIP">'+esc(data.ip)+'</span>':''),data.paired?'linked':'offline')}
      <div>${view===0?btn('backup:'+current,'<kbd>X</kbd>备份')+btn('history:'+current+':'+data.player,'<kbd>Y</kbd>版本历史'):''}
        ${btn('back','<kbd>B</kbd>返回')}${btn('confirm','<kbd>A</kbd>确认')}</div>
    </footer>`;
}
function saveHome(){
  const active=library()[current],list=saves(current), last=list[0];
  const indices=library().map((g,i)=>i).filter(i=>library()[i].installed);
  if(data.sort) indices.sort((a,b)=>library()[a].title.localeCompare(library()[b].title,'zh'));
  else indices.sort((a,b)=>(saves(b)[0]?.seq||0)-(saves(a)[0]?.seq||0));
  const restored=active.restored[data.player];
  return `<div class="featured">
    <div class="statusLine">${icon(last?'done':'disk',19)} ${!data.paired?'离线模式':restored?'上次导入 v'+restored:last?'已备份 · v'+last.v:'尚未备份'}<i></i><span>${active.localMissing?'暂无本机存档':'本机存档 '+active.mb+' MB'}</span></div>
    <h1>${esc(active.title)}</h1>
    <div class="saveMeta">${icon('clock',18)}${last?'上次备份　'+last.time:'从未备份'} <em></em> ${icon('layers',19)}${list.length} 个版本</div>
    <div class="heroButtons">${btn('backup:'+current,'备份到服务器','primary','cloud')}${btn('history:'+current+':'+data.player,'版本历史','glass','history')}</div>
    </div>
    <section class="shelf"><div class="shelfTop"><h3>我的存档 <small>${indices.length}</small></h3>
    ${btn('sort',data.sort?'按名称排序':'最近备份','sort','sort')}</div>
    <div class="rail">${indices.map(i=>btn('select:'+i,art(i)+`<span class="gameName">${esc(library()[i].title)}</span>`,
      'cover'+(i===current?' chosen':''),'',`aria-pressed="${i===current}"`)).join('')}</div></section>`;
}
function consoleLibrary(){
  return `<section class="inside"><div class="sectionBar"><h2>游戏库</h2><span>${icon('disk')} SD 卡可用 ${gb(data.space)}</span>${searchBar()}</div>
    <div class="libraryGrid" id="cards">${cards(true)}</div></section>`;
}
function searchBar(){
  return `<label class="search">${icon('search',18)}<input type="search" id="query" placeholder="搜索游戏名称或 Title ID" aria-label="搜索游戏" value="${esc(query)}"></label>`;
}
function cards(sw){
  if(sw&&!data.paired) return empty('请在设置中连接服务器');
  return library().map((g,i)=>{
    if(!matches(g,i)||(sw&&!g.published))return '';
    let state=sw?(g.installed?'已安装':running(i)?'任务中':'可下载'):(g.published?'已上架':'待上架');
    return btn('game:'+i,art(i)+`<div><b>${esc(g.title)}</b>${health(state,state==='待上架'?'amber':state==='已安装'?'gray':'')}</div>
       <small>v${esc(g.version)}　·　${gb(g.size)}　·　NSP</small>`,'gameCard');
  }).join('')||empty('没有符合条件的游戏');
}
function consoleTasks(){
  return `<section class="inside"><div class="sectionBar"><h2>传输任务</h2><span>${esc(data.device)}</span></div>
  <div id="jobs">${taskList(true)}</div></section>`;
}
function fields(){
  return `<div class="fields"><label>服务器 IP<input id="ip" value="${esc(data.ip)}" required></label>
    <label>端口<input type="number" min="1" max="65535" id="port" value="${esc(data.port)}"></label></div>`;
}
function consoleSettings(){
  return `<section class="inside"><div class="sectionBar"><h2>连接设置</h2></div><div class="settingsGrid">
    <div class="panel"><h3>服务器 ${health(connected(),data.paired?'':'gray')}</h3>${fields()}
      <label>主机名称<input id="device" value="${esc(data.device)}" maxlength="24"></label>
      <div class="actions">${btn('test','测试连接','secondary','wifi')}${btn('connect',data.paired?'保存设置':'输入配对码','primary')}</div></div>
    <div class="panel"><h3>用户与设备</h3>
    ${btn('players',avatar(data.player)+names[data.player]+' · 切换玩家'+icon('right'),'settingRow')}
    <p class="muted">SD 卡可用空间　${gb(data.space)}</p>
    ${data.paired?btn('unpair','解除配对','secondary danger','logout'):'<p>在网页端「设备与玩家」中添加 Switch。</p>'}</div></div></section>`;
}
function matches(g,i){
  return (g.title+idFor(i)).toLowerCase().includes(query.trim().toLowerCase());
}

function webUI(){
  if(!data.logged) return `<div class="loginPage">${art(0)}<form class="loginBox" id="loginForm">
    ${icon('lock',30)}<h2>登录 Switch Vault</h2><p class="muted">家庭服务器 · ${esc(data.ip)}:${esc(data.port)}</p>
    <label>管理员密码<input type="password" id="password" placeholder="演示密码 vault" autocomplete="off" required></label>
    <small>仅限演示，请勿输入真实密码。</small><p class="error" role="alert"></p>
    <button class="primary" type="submit">登录管理端</button></form></div>`;
  return `<aside class="sidebar">
    <div class="node">${icon('server',25)}<div><b>家庭服务器</b><small><i class="dot"></i>在线 · Linux</small></div></div>
    <nav>${pages.map((n,i)=>btn('page:'+i,n,i===page?'active':'',navIcons[i])).join('')}</nav>
    ${btn('logout',icon('user')+'<span>管理员</span>'+icon('logout',17),'account','','title="退出登录"')}
    </aside>
    <section class="workspace"><header class="pageTitle"><h1>${pages[page]}</h1><div class="actions">
    ${page===1?btn('trashView',filter==='trash'?'返回存档库':'回收站','secondary',filter==='trash'?'left':'trash'):''}
    ${page<2?btn('uploadSave','上传存档',page?'primary':'secondary','cloud'):''}
    ${[0,2,3].includes(page)?btn('uploadGame','上传游戏','primary','plus'):''}
    ${page===4?btn('pair','添加 Switch','primary','plus'):''}</div></header>
    ${[overview,webSaves,webLibrary,webTasks,devices,webSettings][page]()}</section>`;
}
function head(title,target){
  return `<div class="boxTitle"><h3>${title}</h3>${btn('page:'+target,'查看全部'+icon('right',15),'link')}</div>`;
}
function allSaves(){
  return library().flatMap((g,i)=>g.saves.flatMap((list,p)=>list.map(s=>({g,i,p,s}))))
    .sort((a,b)=>b.s.seq-a.s.seq);
}
function overview(){
  const rows=allSaves().filter(r=>!r.s.deleted);
  const total=library().filter(g=>g.published).length;
  const active=data.tasks.filter(t=>t.phase!=='done').length;
  const used=library().reduce((sum,g)=>sum+g.size,0);
  return `<div class="metrics">
    <div class="box"><div>${icon('disk')}服务器存储</div><strong>${used.toFixed(1)} <small>/ 512 GB</small></strong>
      <div class="bar"><i style="width:${used/512*100}%"></i></div></div>
    <div class="box"><div>${icon('save')}存档版本</div><strong>${rows.length} <small>份</small></strong><small>来自 ${new Set(rows.map(r=>r.i)).size} 款游戏</small></div>
    <div class="box"><div>${icon('pad')}游戏库</div><strong>${total} <small>款</small></strong><small>${library().length-total} 款待上架</small></div>
    <div class="box"><div>${icon('swap')}未完成任务</div><strong>${active} <small>项</small></strong><small>${data.tasks.filter(t=>t.phase==='stopped').length} 项等待续传</small></div>
    </div>
    <div class="overviewGrid"><div class="box">${head('最近备份',1)}
     ${rows.slice(0,5).map(({s,g,i,p})=>btn(`history:${i}:${p}`,art(i,'thumb')+
       `<div class="grow"><b>${esc(g.title)} <small>v${s.v}</small></b><small>${names[p]} · ${esc(s.note)}</small></div><time>${s.time}</time>${icon('right',17)}`,'recent')).join('')||empty('暂无备份')}
    </div><div class="sideBoxes">
      <div class="box">${head('传输任务',3)}<div id="jobs">${taskList(false,true)}</div></div>
      <div class="box">${head('我的设备',4)}${deviceRow(0)}${deviceRow(1)}</div></div></div>`;
}
function selectBox(id,label,options,val){
  return `<select id="${id}" aria-label="${label}">${options.map(([v,l])=>`<option value="${v}" ${val==v?'selected':''}>${esc(l)}</option>`).join('')}</select>`;
}
const playerOptions=()=>names.map((n,i)=>[i,n]);
function webSaves(){
  return `<div class="filters">${searchBar()}
    ${selectBox('owner','玩家',[['all','所有玩家'],...playerOptions()],owner)}
    ${selectBox('source','来源',[['all','全部来源'],...platforms.map((v,i)=>[i,v])],sortSource)}
    ${filter==='trash'?health('回收站 · 保留 30 天','amber'):selectBox('filter','版本筛选',[['all','全部版本'],['fav','仅收藏']],filter)}
    </div><div id="saveRows" class="box tableBox"></div>`;
}
function fillSaveList(){
  const rows=allSaves().filter(({g,i,p,s})=>matches(g,i)&&(owner==='all'||p==owner)&&(sortSource==='all'||sortSource==s.from)
   && (filter==='trash'?s.deleted:(!s.deleted&&(filter!=='fav'||s.fav))));
  $('#saveRows').innerHTML=!rows.length?empty('没有符合条件的存档'):`<table><thead><tr><th>游戏 / 备注</th><th>玩家</th><th>版本</th><th>来源</th><th>备份时间</th><th>操作</th></tr></thead>
  <tbody>${rows.map(({s,g,i,p})=>{
    const key=`${i}:${p}:${s.v}`;
    return `<tr><td>${btn('history:'+i+':'+p,art(i,'thumb')+'<div><b>'+esc(g.title)+'</b><small>'+esc(s.note)+'</small></div>','rowName')}</td>
      <td>${names[p]}</td><td>v${s.v}</td><td>${platforms[s.from]}</td><td>${s.time}</td>
      <td>${s.deleted?btn('recover:'+key,'恢复','link','reset'):
        tool('fav:'+key,'star',s.fav?'取消收藏':'收藏',s.fav?'favorite':'')+tool('edit:'+key,'edit','编辑备注')+tool('download:'+key,'download','下载演示存档')+tool('trash:'+key,'trash','移入回收站')}</td></tr>`;
  }).join('')}</tbody></table>`;
}
function webLibrary(){
  return `<div class="filters">${searchBar()}<span class="muted">共 ${library().length} 款游戏</span></div>
    <div class="libraryGrid" id="cards">${cards(false)}</div>`;
}
function webTasks(){ return `<div class="box" id="jobs">${taskList(false)}</div>`; }
function deviceRow(i,edit=false){
  const paired=i?data.second:data.paired;
  return `<div class="deviceRow">${icon('pad',25)}<div class="grow"><b>${esc(i?platforms[1]:data.device)}</b>
    <small>${paired?i?'阿遥 · 昨天 22:46':'小林、阿遥 · 本机':'等待重新配对'}</small></div>
    ${health(!paired?'已解除':i?'离线':'在线',i||!paired?'gray':'')}
    ${edit?(paired?btn('unpair:'+i,'撤销授权','secondary danger'):btn('pair','重新配对','secondary')):''}</div>`;
}
function devices(){
  return `<div class="box spaced"><h3>已知设备</h3>${deviceRow(0,true)}${deviceRow(1,true)}</div>
    <div class="box spaced"><h3>玩家档案</h3>${names.map((n,p)=>`<div class="deviceRow">${avatar(p)}<b>${n}</b><span class="muted">${allSaves().filter(r=>r.p===p&&!r.s.deleted).length} 份存档</span></div>`).join('')}</div>`;
}
function webSettings(){
  return `<div class="box spaced"><h3>家庭服务器</h3>
     ${facts([['访问地址',`https://${data.ip}:${data.port}`],['证书指纹（预览）','3E:5C:AB:2F:96:11'],['存档预留空间','1 GB'],['未完成上传保留时间','7 天'],['回收站保留时间','30 天']])}
     ${btn('logout','退出登录','secondary','logout')}</div>`;
}
function facts(rows){
  return '<dl>'+rows.map(([l,v])=>`<div><dt>${esc(l)}</dt><dd>${esc(v)}</dd></div>`).join('')+'</dl>';
}

const running=i=>data.tasks.some(t=>t.kind==='down'&&t.art===i&&t.phase!=='done');
const phases={active:'传输中',paused:'已暂停',stopped:'上传中断',check:'校验中',install:'安装中',verify:'核实版本',done:'已完成'};
function taskList(sw,short=false){
  let list=data.tasks.map((t,i)=>({t,i})).filter(({t})=>!sw||t.kind!=='up');
  if(short)list=list.filter(({t})=>t.phase!=='done').slice(0,1);
  return list.map(({t,i})=>{
    const up=t.kind==='up', isDone=t.phase==='done';
    const detail=t.kind==='save'?'已备份至服务器':t.kind==='restore'?'存档已导入':isDone?(up?'上传完成':'安装成功'):
      t.phase==='stopped'?'等待续传':t.phase==='active'?(up?'上传中':'下载中'):phases[t.phase];
    const commands=t.phase==='stopped'?btn('resume:'+i,'选择原文件继续','secondary','upload'):
      ['paused','active'].includes(t.phase)?tool('toggle:'+i,t.phase==='active'?'pause':'play',t.phase==='active'?'暂停':'继续'):'';
    return `<div class="job ${short?'compact':''}">${short?'':art(t.art,'thumb')}<div class="grow">
       <div class="between"><b>${esc(t.file||t.title)}</b>${health(detail,t.phase==='stopped'?'amber':'')}</div>
       ${isDone?'':`<div class="bar"><i style="width:${t.progress}%"></i></div><small>${gb(t.size*t.progress/100)} / ${gb(t.size)}　${t.progress}% ${t.phase==='active'?' · 48 MB/s':''}</small>`}
       </div><div class="jobBtns">${commands}${commands?tool('cancelTask:'+i,'cross','取消传输'):''}
       ${isDone&&up?btn('game:'+t.art,'查看游戏','link'):''}</div></div>`;
  }).join('')||empty('暂无传输任务');
}
function redrawTasks(){
  const block=$('#jobs');
  if(block) block.innerHTML=taskList(mode==='switch',mode==='web'&&page===0);
}
setInterval(()=>{
  let changed=false,finished=false;
  for(const t of data.tasks){
    if(['paused','stopped','done'].includes(t.phase)) continue;
    changed=true;
    if(t.phase==='active'){
      t.progress=Math.min(100,t.progress+4);
      if(t.progress===100)t.phase='check';
    }else{
      if(++t.ticks<3)continue;
      t.ticks=0;
      if(t.phase==='check' && t.kind==='up'){
        t.art=library().push({title:t.title,size:t.size,version:'1.0.0',mb:0,published:false,installed:false,saves:[[],[]],restored:{},undo:{}})-1;
        t.phase='done'; finished=true; toast('模拟上传完成，游戏待上架');
      }else if(t.phase==='check')t.phase='install';
      else if(t.phase==='install')t.phase='verify';
      else{
        library()[t.art].installed=true;library()[t.art].localMissing=true;data.space-=t.size;t.phase='done';finished=true;
        toast('模拟安装完成 · '+t.title);
      }
    }
  }
  if(finished)render();else if(changed)redrawTasks();
},500);
function openBox(title,body,actions='',wide=false){
  modal.className=(mode==='switch'?'night':'day')+(wide?' wide':'');
  modal.innerHTML=`<div class="modalHead"><h2 id="boxTitle">${esc(title)}</h2>${tool('close','cross','关闭')}</div>
    <div class="modalBody">${body}</div>${actions?'<div class="modalActions">'+actions+'</div>':''}`;
  modal.setAttribute('aria-labelledby','boxTitle');
  if(!modal.open)modal.showModal();
  $('.modalBody',modal).scrollTop=0;
  const first=$('input:not([type="file"]),.modalBody button,.modalActions .primary',modal);
  if(first)first.focus({preventScroll:true});
}
function ask(title,body,action,label,danger=false){
  openBox(title,body,btn('close','取消','secondary')+btn(action,label,danger?'destructive':'primary'));
}
function versionList(i,p){
  const g=library()[i],sw=mode==='switch',list=saves(i,p);
  if(sw&&!data.paired)return toast('请先在设置中连接服务器');
  openBox('版本历史',`<div class="recent versionHead">${art(i,'thumb')}<div class="grow"><b>${esc(g.title)} · ${names[p]}</b>
    <small>游戏 v${g.version}　·　${list.length} 个版本</small></div>
    ${sw&&g.undo[p]?btn(`restore:${i}:${p}:${g.undo[p]}`,'撤销导入','secondary','reset'):''}</div>
    <div class="versions">${list.map(s=>`<div class="version">
      <b class="versionId">v${s.v}</b><div class="grow"><b>${esc(s.note)} ${s.fav?icon('star',15):''} ${g.restored[p]===s.v?health('上次导入'):''}</b>
      <small>${s.time} · ${platforms[s.from]} · ${g.mb} MB</small></div>
      ${btn((sw?'restore:':'download:')+i+':'+p+':'+s.v,sw?'导入':'下载','secondary','download')}</div>`).join('')||empty('还没有版本，先备份一次本机存档。')}</div>`,
      sw?btn('backup:'+i,'备份当前进度','primary','cloud'):btn('uploadSave:'+i+':'+p,'上传新版本','primary','cloud'),true);
}
function restoreBox(i,p,v){
  const s=getSave(i,p,v),g=library()[i];
  openBox('确认导入 v'+v,`<p class="lead">${esc(g.title)} · ${esc(s.note)}</p>`+
    facts([['来源',platforms[s.from]+' · '+s.time],['目标',data.device+' · '+names[p]],['游戏版本','v'+g.version]])+
    `<div class="advice">${icon('shield',23)}<span>${s.from===2?'外部存档，请核对游戏和玩家。':''}导入会替换当前进度，开始前将自动备份为 v${g.saves[p][0].v+1}。请先关闭游戏。</span></div>`,
    btn('close','返回','secondary')+btn(`hold:${i}:${p}:${v}`,'<span>长按 2 秒备份并导入</span>','primary hold'));
}
function stopHold(){
  clearTimeout(holdTimer);holdTimer=null;releaseKey=null;$('.hold',modal)?.classList.remove('holding');
}
function startHold(el,key){
  if(holdTimer)return;
  const [,i,p,v]=el.dataset.act.split(':').map(Number);
  el.classList.add('holding');releaseKey=key;
  holdTimer=setTimeout(()=>{
    stopHold();busy=true;
    const before=addSave(i,p,'导入前自动备份',0);
    const g=library()[i];g.restored[p]=v;g.undo[p]=before;
    modal.innerHTML='<div class="modalBody"><h3>正在写入并核对存档…</h3></div>';
    setTimeout(()=>{
      busy=false;
      data.tasks.unshift({title:g.title,kind:'restore',art:i,phase:'done'});
      render();openBox('已导入 v'+v,`<div class="advice">${icon('done')}已保护原进度，随时可以从 v${before} 恢复。</div>`,
      btn(`restore:${i}:${p}:${before}`,'恢复导入前进度','secondary')+btn('close','完成','primary'));
    },850);
  },2000);
}
function gameBox(i){
  const g=library()[i],sw=mode==='switch',peak=g.size*2;
  const rows=[['Title ID',idFor(i)],['游戏版本','v'+g.version+' · 本体'],['安装包','NSP · '+gb(g.size)]];
  if(sw)rows.push(['安装目标','SD 卡 · 可用 '+gb(data.space)],['预计峰值占用',gb(peak)]);
  let action=sw?g.installed?btn('close','已安装','secondary'):running(i)?btn('goTasks','查看任务','primary'):
    data.space<peak?health('空间不足，还需 '+gb(peak-data.space),'amber'):btn('install:'+i,'下载并安装','primary','download'):
    btn('publish:'+i,g.published?'下架游戏':'确认上架',g.published?'secondary danger':'primary');
  openBox(g.title,art(i,'banner')+facts(rows),btn('close','返回','secondary')+action);
}

function fileBox(type,i,p){
  const save=type==='save',resume=type==='resume',task=resume&&data.tasks[i];
  pendingFile=null;
  const expected=task?.file||(save?library()[i].title+'.zip':'极光列车.nsp');
  openBox(resume?'继续上传':save?'上传存档':'上传游戏',`
    ${resume?'<p>'+esc(expected)+' · 已保留 '+task.progress+'% 的进度</p>':''}
    <label class="drop">${icon('cloud',30)}<b id="picked">选择或拖入 ${save?'ZIP 存档':'NSP 游戏包'}</b>
    <small>仅预览文件名和大小，不读取或上传内容</small><input type="file" id="filePick" accept="${save?'.zip':'.nsp'}"></label>
    ${btn(`sample:${type}:${i}`,'使用示例文件 · '+esc(expected),'link sample','file')}
    ${save?`<label>目标游戏${selectBox('targetGame','游戏',library().map((g,n)=>[n,g.title]),i)}</label>
     <label>玩家档案${selectBox('targetPlayer','玩家',playerOptions(),p)}</label>`:''}
    <p class="error" role="alert"></p>`,
    btn('close','取消','secondary')+btn('fileSubmit:'+type+':'+i,save?'添加新版本':resume?'继续上传':'开始上传','primary'));
}
function chooseFile(file){
  if(!file)return;
  pendingFile={name:file.name,size:file.size};
  $('#picked').textContent=file.name+' · '+(file.size>1e8?gb(file.size/1e9):(file.size/1e6).toFixed(1)+' MB');
  $('.error',modal).textContent='';
}
function submitFile(type,i){
  const save=type==='save', error=t=>$('.error',modal).textContent=t;
  const f=pendingFile;
  if(!f || !f.size || !(save?/\.zip$/i:/\.nsp$/i).test(f.name))return error('请选择有效的 '+(save?'ZIP':'NSP')+' 文件');
  if(save){
    const n=+$('#targetGame').value,p=+$('#targetPlayer').value;
    const version=addSave(n,p,f.name.slice(0,-4),2);
    if(!library()[n].mb)library()[n].mb=+(f.size/1e6).toFixed(2);
    page=1;query='';owner=sortSource=filter='all';toast('网页存档已加入版本历史 · v'+version);
  }else{
    if(type==='resume'){
      const t=data.tasks[i];
      if(f.name!==t.file||f.size!==Math.round(t.size*1e9))return error('与原文件名称或大小不符，请重新选择');
      t.phase='active';t.ticks=0;
    }else{
      const title=f.name.slice(0,-4);
      if(!title||library().some(g=>g.title===title)||data.tasks.some(t=>t.file===f.name))return error('文件名为空或该游戏已经存在');
      data.tasks.unshift({file:f.name,title,size:f.size/1e9,progress:0,ticks:0,kind:'up',phase:'active',art:library().length});
    }
    page=3;
  }
  closeBox();render();
}
function closeBox(){if(busy)return;stopHold();modal.close();modal.innerHTML='';}
function changeView(i){closeBox();query='';view=(i+4)%4;render();}
function goPage(i){closeBox();page=i;query='';filter=owner=sortSource='all';render();}
function demoDownload(i,p,v){
  const s=getSave(i,p,v);
  const a=document.createElement('a');
  a.download='SwitchVault-'+idFor(i)+'-v'+v+'-demo.json';
  a.href='data:application/json;charset=utf-8,'+encodeURIComponent(JSON.stringify({demo:true,game:library()[i].title,player:names[p],...s},null,2));
  a.click();toast('仅导出演示清单 JSON，不包含真实存档');
}
function address(){
  const ip=$('#ip').value.trim(),port=$('#port').value,name=$('#device').value.trim();
  if(!/^(\d{1,3}\.){3}\d{1,3}$/.test(ip)||ip.split('.').some(n=>+n>255)||!Number.isInteger(+port)||+port<1||+port>65535||!name){
    toast('请填写有效的 IPv4 地址、端口和主机名称');return false;
  }
  return {ip,port,device:name};
}
function doAction(action){
  const [cmd,a,b,c]=action.split(':'),i=Number(a),p=Number(b),v=Number(c);
  const g=library()[i];
  switch(cmd){
    case 'mode':return setMode(a);
    case 'reset':return ask('重置演示数据？','<p>将还原两个界面的初始存档、任务与配对状态。</p>','clear','确认重置');
    case 'clear':data=initial();page=view=current=0;closeBox();setMode(mode);return toast('演示数据已重置');
    case 'full':
      if(document.fullscreenElement)document.exitFullscreen();
      else if(document.body.classList.contains('immersive'))document.body.classList.remove('immersive');
      else document.documentElement.requestFullscreen().catch(()=>document.body.classList.add('immersive'));
      return;
    case 'close':return closeBox();
    case 'view':return changeView(i);
    case 'next':return changeView(view+1);
    case 'prev':return changeView(view-1);
    case 'page':return goPage(i);
    case 'back':if(modal.open)return closeBox();if(view)return changeView(0);return doAction('players');
    case 'confirm':return !view?versionList(current,data.player):$('.inside button')?.click();
    case 'players':return openBox('选择玩家',names.map((n,j)=>btn('player:'+j,avatar(j)+n+(j===data.player?icon('check'):''),'settingRow')).join(''));
    case 'player':data.player=i;break;
    case 'select':if(current===i)return versionList(i,data.player);current=i;break;
    case 'sort':data.sort=!data.sort;break;
    case 'history':return versionList(i,p);
    case 'backup':
      if(!data.paired)return toast('请先连接服务器');
      if(g.localMissing)return toast('请先在游戏中创建本机存档');
      return ask('备份到服务器',`<p class="lead">${esc(g.title)} · ${names[data.player]}</p><p class="muted">本机存档 ${g.mb} MB · 请先关闭游戏</p>
        <label>备份备注（选填）<input maxlength="36" id="note" placeholder="例如，进入神殿前"></label>`,'saveNow:'+i,'确认备份');
    case 'saveNow':{
      const n=addSave(i,data.player,$('#note').value.trim(),0);
      data.tasks.unshift({kind:'save',title:g.title,art:i,phase:'done'});
      toast('备份成功 · 新版本 v'+n);break;
    }
    case 'restore':
      if(g.localMissing)return openBox('尚无本机存档','<p>请用目标用户进入游戏并保存一次，再回来导入。</p>',btn('close','知道了','primary'));
      return restoreBox(i,p,v);
    case 'hold':return;
    case 'game':return gameBox(i);
    case 'install':
      data.tasks.unshift({kind:'down',title:g.title,size:g.size,progress:0,ticks:0,phase:'active',art:i});
      return changeView(2);
    case 'goTasks':return changeView(2);
    case 'publish':
      if(g.published && running(i))return toast('该游戏正在传输，请先取消任务');
      g.published=!g.published;toast(g.published?'已上架，可在 Switch 游戏库查看':'游戏已下架');break;
    case 'toggle':data.tasks[i].phase=data.tasks[i].phase==='paused'?'active':'paused';return redrawTasks();
    case 'cancelTask':{
      const t=data.tasks[i];if(t.phase==='active')t.phase='paused';
      return ask('取消传输？','<p>已暂停的进度将被清除。</p>','dropTask:'+i,'确认取消',true);
    }
    case 'dropTask':data.tasks.splice(i,1);break;
    case 'resume':return fileBox('resume',i);
    case 'uploadGame':return fileBox('game',0);
    case 'uploadSave':return fileBox('save',i||0,p||0);
    case 'sample':{
      const save=a==='save',t=a==='resume'&&data.tasks[p];
      return chooseFile({name:t?t.file:save?library()[p].title+'.zip':'极光列车.nsp',size:t?Math.round(t.size*1e9):save?24600000:8200000000});
    }
    case 'fileSubmit':return submitFile(a,p);
    case 'trashView':filter=filter==='trash'?'all':'trash';break;
    case 'fav':getSave(i,p,v).fav=!getSave(i,p,v).fav;return fillSaveList();
    case 'edit':return ask('编辑备注',`<label>版本 v${v}<input id="note" maxlength="36" value="${esc(getSave(i,p,v).note)}"></label>`,`rename:${i}:${p}:${v}`,'保存');
    case 'rename':getSave(i,p,v).note=$('#note').value.trim()||'未命名';break;
    case 'download':return demoDownload(i,p,v);
    case 'trash':
      if(getSave(i,p,v).fav)return toast('请先取消收藏');
      if(g.undo[p]===v)return toast('这是最近一次导入的恢复点，请保留');
      return ask('移入回收站？','<p>版本 v'+v+' 将保留 30 天。</p>',`remove:${i}:${p}:${v}`,'移入回收站',true);
    case 'remove':case 'recover':getSave(i,p,v).deleted=cmd==='remove';break;
    case 'logout':
      data.logged=false;history.replaceState(null,'','#login');
      for(const t of data.tasks)if(t.kind==='up'&&t.phase==='active')t.phase='stopped';
      break;
    case 'unpair':return ask('解除设备配对？','<p>存档历史会保留，再次连接需要新的配对码。</p>','unlink:'+(i||0),'解除配对',true);
    case 'unlink':if(i)data.second=false;else data.paired=false;break;
    case 'pair':
      data.code=String(Math.floor(Math.random()*900000)+100000);data.expiry=Date.now()+300000;
      return openBox('添加 Switch',`<p>请在 Switch 设置中输入以下一次性配对码。</p><strong class="code">${data.code}</strong>
        <p class="muted">5 分钟内有效 · 指纹 3E:5C:AB:2F:96:11</p>`,btn('toPair','前往 Switch 配对','primary'));
    case 'toPair':closeBox();view=3;setMode('switch');return doAction('code');
    case 'test':if(address())toast('模拟连接成功 · 指纹 3E:5C:AB:2F:96:11');return;
    case 'connect':{
      const addr=address();if(!addr)return;
      if(!data.paired||addr.ip!==data.ip||addr.port!==data.port)return doAction('code');
      Object.assign(data,addr);toast('设置已保存');break;
    }
    case 'code':return ask('配对服务器','<label>6 位配对码<input id="pin" inputmode="numeric" maxlength="6" placeholder="由网页端生成"></label><p>请核对服务器指纹 3E:5C:AB:2F:96:11</p><p class="error"></p>','pairNow','确认配对');
    case 'pairNow':
      if(!data.code||data.code!==$('#pin').value||Date.now()>data.expiry){$('.error',modal).textContent='配对码无效或已过期，请从网页端重新获取';return;}
      Object.assign(data,address());data.code='';data.paired=true;toast('已连接到家庭服务器');break;
  }
  closeBox();render();
}

document.addEventListener('click',e=>{
  const el=e.target.closest('[data-act]');
  if(el)doAction(el.dataset.act);
  if(e.target===modal){
    const r=modal.getBoundingClientRect();
    if(e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom)closeBox();
  }
});
modal.addEventListener('cancel',e=>{e.preventDefault();closeBox();});
modal.addEventListener('pointerdown',e=>{
  const el=e.target.closest('.hold');if(el&&e.button===0){el.setPointerCapture(e.pointerId);startHold(el,'pointer');}
});
for(const ev of ['pointerup','pointercancel','lostpointercapture'])modal.addEventListener(ev,stopHold);
window.addEventListener('blur',stopHold);
document.addEventListener('fullscreenchange',()=>document.body.classList.toggle('immersive',!!document.fullscreenElement));
document.addEventListener('submit',e=>{
  e.preventDefault();
  if(e.target.id==='loginForm'){
    if($('#password').value!=='vault')return $('.error').textContent='密码不正确，请使用演示密码 vault';
    data.logged=true;history.replaceState(null,'','#web');goPage(0);
  }
});
document.addEventListener('input',e=>{
  if(e.target.id!=='query')return;
  query=e.target.value;
  if($('#cards'))$('#cards').innerHTML=cards(mode==='switch');else fillSaveList();
});
document.addEventListener('change',e=>{
  if(e.target.id==='filePick')return chooseFile(e.target.files[0]);
  if(e.target.id==='owner')owner=e.target.value;
  if(e.target.id==='source')sortSource=e.target.value;
  if(e.target.id==='filter')filter=e.target.value;
  if($('#saveRows'))fillSaveList();
});
for(const event of ['dragover','drop'])document.addEventListener(event,e=>{
  e.preventDefault();
  if(event==='drop'&&$('#filePick'))chooseFile(e.dataTransfer.files[0]);
});
document.addEventListener('keydown',e=>{
  const key=e.key.toLowerCase();
  if(key==='escape'&&!modal.open&&document.body.classList.contains('immersive')){
    if(!document.fullscreenElement)document.body.classList.remove('immersive');return;
  }
  if(['INPUT','SELECT'].includes(e.target.tagName)){
    if(key==='enter'&&modal.open)$('.modalActions .primary',modal)?.click();
    if(key==='escape'&&!modal.open)e.target.blur();
    return;
  }
  if(mode!=='switch'||busy)return;
  if(modal.open&&$('.hold',modal)&&(key==='a'||(['enter',' '].includes(key)&&e.target.closest('.hold')))){
    e.preventDefault();if(!e.repeat)startHold($('.hold',modal),key);return;
  }
  if(key==='b'||(key==='escape'&&!modal.open)){e.preventDefault();return doAction('back');}
  if(!modal.open){
    if(key==='q'||key==='e')return doAction(key==='q'?'prev':'next');
    if(view===0){
      if(key==='x')return doAction('backup:'+current);
      if(key==='y')return versionList(current,data.player);
      if(key==='arrowleft'||key==='arrowright'){
        e.preventDefault();
        const items=[...document.querySelectorAll('.cover')],at=items.indexOf($('.chosen'));
        const next=items[(at+(key==='arrowright'?1:-1)+items.length)%items.length];
        if(next!==items[at])next?.click();return;
      }
    }
  }
  if(key==='a'||key==='enter'){
    if(key==='enter'&&e.target.tagName==='BUTTON')return;
    e.preventDefault();
    if(modal.open)(modal.contains(e.target)&&e.target.tagName==='BUTTON'?e.target:$('.modalActions .primary',modal))?.click();
    else if(root.contains(e.target)&&e.target.tagName==='BUTTON')e.target.click();
    else doAction('confirm');
  }
  if(key.startsWith('arrow')){
    const scope=modal.open?modal:$('.inside')||root;
    const items=[...scope.querySelectorAll('button:not([disabled]),input')];
    if(!items.length)return;
    e.preventDefault();
    const at=items.indexOf(document.activeElement);
    const increment=(key==='arrowup'||key==='arrowleft'?-1:1)*
      (!modal.open&&view===1&&['arrowup','arrowdown'].includes(key)?3:1);
    items[at<0?0:(at+increment+items.length)%items.length]?.focus();
  }
});
document.addEventListener('keyup',e=>{if(e.key.toLowerCase()===releaseKey)stopHold();});
render();
