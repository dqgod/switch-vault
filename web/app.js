import {request, pathId, base, key} from './api.js';
import {
  $, esc, MiB, bytes, time, duration, empty, badge, facts, meter, btn, tool, options, field, picker,
  pickName, artwork, modal, toast, report, closeBox, box, confirmBox,
} from './ui.js';
import * as uploads from './uploads.js';

const root = $('#app');
const sections = {
  home:['概览','grid',overview],
  saves:['存档库','save',saveLibrary],
  games:['游戏库','pad',gameLibrary],
  tasks:['传输任务','swap',taskList],
  devices:['设备与玩家','devices',devicePage],
  settings:['设置','settings',settingsPage],
};
let state = null, requestNumber = 0, page = 'home', filters = {}, connecting = false;
const find = (kind,id) => state[kind].find(item => item.id === id);
const versions = () => state.saves.filter(save => !save.deleted);
const byTitle = id => state.games.find(game => game.titleId === id && game.cover);
const roleName = (arr,item) => arr.some(r => r.id !== item.id && r.name === item.name)
  ? `${item.name} · ${item.id.slice(-6)}` : item.name;
const player = id => find('profiles',id) ? roleName(state.profiles,find('profiles',id)) : '未知玩家';
const device = id => !id ? '网页上传' : find('devices',id) ? roleName(state.devices,find('devices',id)) : '未知设备';
const source = s => s.external ? '外部导入' : device(s.deviceId);
const gameName = s => s.title || s.titleId || '未命名';
const matches = s => `${s.title} ${s.titleId}`.toLowerCase().includes((filters.query || '').trim().toLowerCase());
const jobs = () => uploads.merge(state.tasks);
const incomplete = t => !['done','canceled'].includes(t.status);
const hint = message => `<p class="advice">${icon('info')}<span>${esc(message)}</span></p>`;
const fingerprint = () => state.settings.fingerprint?.toLowerCase().match(/.{1,8}/g)?.join(' ') || '未取得';
function backupReminder(s) {
  const last = Date.parse(s.lastBackupAt);
  if (!Number.isFinite(last)) return '尚无服务器备份记录。请用部署工具执行一次停服备份。';
  const days = Math.floor((Date.now() - last) / 86400000);
  if (days >= s.backupDays) return `上次服务器备份距今 ${days} 天，请用部署工具执行停服备份。`;
  return '';
}

function login(message='') {
  if (new URLSearchParams(location.search).get('sso') === 'failed') {
    history.replaceState(null, '', '/');
    message = '统一登录未完成，请重试或使用管理员密码。';
  }
  stopLogSearch();
  requestNumber++;
  connecting = false;
  state = null;
  filters = {};
  uploads.clear();
  closeBox(true);
  $('#notice').classList.remove('show');
  document.title = '登录 · Switch Vault';
  root.innerHTML = `<main class="loginPage">
    <form class="loginBox" id="login">
      <div class="identity"><img src="/vault.svg" width="40" height="40" alt="">Switch Vault</div>
      <h1>管理员登录</h1>
      <p class="muted">${icon('server',16)} ${esc(location.host)}</p>
      ${field('管理员密码','password','','type="password" autocomplete="current-password" required maxlength="512"')}
      <p id="loginError" class="error" role="alert">${esc(message)}</p>
      <button class="primary" type="submit">${icon('lock')}登录管理端</button>
    </form></main>`;
  const form = $('#login');
  fetch('/sso/status', {credentials:'omit'})
    .then(response => response.ok && response.json())
    .then(info => {
      if (info?.enabled === true && form.isConnected) {
        form.insertAdjacentHTML('beforeend', `<a class="secondary sso" href="/sso/login">${icon('shield')}统一登录</a>`);
      }
    })
    .catch(() => {}); // The password form stays usable without SSO.
  $('#password').focus();
  form.onsubmit = async event => {
    event.preventDefault();
    const button = $('button',event.target);
    if (button.disabled) return;
    button.disabled = true;
    $('#loginError').textContent = '正在验证…';
    try {
      await request('/sessions','POST',{password:$('#password').value},{allow401:true});
      await refresh();
    } catch (error) {
      if ($('#password')) {
        $('#password').value = '';
        $('#password').focus();
      }
      report(error);
    } finally {
      button.disabled = false;
    }
  };
}
async function logout() {
  await request('/sessions/current','DELETE');
  login();
}
function initialError(error) {
  root.innerHTML = `<div class="empty splash">${icon('server',36)}
    <h2>无法连接家庭服务器</h2><p>${esc(error.message)}</p>${btn('refresh','重新连接','primary','reset')}</div>`;
}
async function refresh(background = false) {
  const n = ++requestNumber;
  connecting = true;
  try {
    const settings = await request('/settings','GET',null,{allow401:!state});
    if (n !== requestNumber) return;
    const endpoints = ['saves','games','tasks','devices','profiles'];
    const rows = await Promise.all(endpoints.map(k => request('/'+k)));
    if (n !== requestNumber) return;
    state = {settings, ...Object.fromEntries(endpoints.map((k,i) => [k,rows[i] || []]))};
    if (!background || !modal.open) {
      render();
      if (page === 'settings' && (!background || !filters.audit.result)) loadLogs(filters.audit.pages);
    } else renderJobs();
  } catch (error) {
    if (n !== requestNumber) return;
    if (error.status === 401) return login();
    if (!state && !$('#login')) return initialError(error);
    if (!state) throw error;
    const message = $('#connection');
    if (message) message.innerHTML = `${esc(error.message)} ${btn('refresh','刷新','link','reset')}`;
    $('#nodeStatus').textContent = '连接异常';
    if (!background) report(error);
  } finally {
    if (n === requestNumber) connecting = false;
  }
}
async function changed(message) {
  await refresh();
  if (state && message) toast(message);
}
function navigate(target, reset=true, taskId='') {
  stopLogSearch();
  page = Object.hasOwn(sections,target) ? target : 'home';
  if (reset) filters = {};
  if (taskId) filters.audit = {term:taskId,pages:['']};
  if (location.hash !== '#'+page) history.pushState(null,'','#'+page);
  if (!state) return;
  render(true);
  if (taskId) $('#auditPanel').scrollIntoView({block:'start'});
  refresh();
}
function header() {
  const [name] = sections[page];
  let controls = '';
  if (page === 'saves') controls += btn('trashView',filters.trash?'返回存档库':'回收站','secondary',filters.trash?'left':'trash');
  if (['home','saves'].includes(page)) controls += btn('addSave','上传存档',page==='home'?'secondary':'primary','cloud');
  if (['home','games','tasks'].includes(page)) controls += btn('addGame','上传游戏','primary','plus');
  if (page === 'devices') controls += btn('newPlayer','新建玩家','secondary','user') + btn('pair','添加 Switch','primary','plus');
  if (page === 'settings') controls += btn('password','修改密码','secondary','lock');
  return `<header class="pageTitle"><h1>${filters.trash?'回收站':name}</h1>
    <div class="actions">${tool('refresh','reset','刷新')}${controls}</div></header>`;
}
function render(reset=false) {
  if (!state) return;
  const typingLog = !reset && document.activeElement?.id === 'logSearch';
  const scroll = reset ? 0 : $('.workspace')?.scrollTop || 0;
  const navScroll = $('nav')?.scrollLeft || 0;
  const focus = document.activeElement?.dataset.act;
  const info = state.settings;
  document.title = `${sections[page][0]} · Switch Vault`;
  root.innerHTML = `<aside class="sidebar">
    <div class="node"><img width="34" height="34" src="/vault.svg" alt="">
      <div class="grow"><b title="${esc(info.name)}">${esc(info.name)}</b>
      <small id="nodeStatus"><i class="dot"></i>在线 · ${esc(({windows:'Windows',linux:'Linux'})[info.os] || info.os)}</small></div></div>
    <nav aria-label="主导航">${Object.entries(sections).map(([id,[name,symbol]]) =>
      btn('go:'+id,name,id===page?'active':'',symbol,id===page?'aria-current="page"':'')).join('')}</nav>
    ${btn('logout',icon('user')+'<span>管理员</span>'+icon('logout',17),'account','','title="退出登录" aria-label="退出登录"')}
    </aside><main class="workspace">
      <div id="connection" role="alert"></div>
      ${header()}${sections[page][2]()}
    </main>`;
  if (page === 'saves') updateSaveTable();
  if (page === 'games') updateGameCards();
  $('nav').scrollLeft = navScroll;
  if (focus && !reset && !modal.open) $(`[data-act="${CSS.escape(focus)}"]`,root)?.focus({preventScroll:true});
  if (typingLog) $('#logSearch')?.focus({preventScroll:true});
  $('.workspace').scrollTop = scroll;
}
function panelHead(title,target) {
  return `<div class="boxTitle"><h3>${esc(title)}</h3>${btn('go:'+target,'查看全部'+icon('right',15),'link')}</div>`;
}
function overview() {
  const s = state.settings, records = versions(), pending = jobs().filter(incomplete);
  const failures = pending.filter(t=> t.status === 'failed').length;
  const published = state.games.filter(g=>g.published).length;
  const used = s.totalBytes - s.freeBytes;
  const known = state.devices.filter(d=>!d.revoked);
  const missing = records.filter(r=>r.available===false).length;
  return `<section class="metrics">
    <div class="box"><div>${icon('disk')}服务器存储</div>
      <strong>${bytes(s.freeBytes)} <small>可用</small></strong>
      ${meter(used,s.totalBytes,'已用容量')}<small>总容量 ${bytes(s.totalBytes)}</small></div>
    <div class="box"><div>${icon('save')}存档版本</div><strong>${records.length} <small>份</small></strong>
      <small>来自 ${new Set(records.map(r=>r.titleId)).size} 款游戏</small></div>
    <div class="box"><div>${icon('pad')}游戏库</div><strong>${published} <small>款已上架</small></strong>
      <small>${state.games.length-published} 款未上架</small></div>
    <div class="box"><div>${icon('swap')}未完成任务</div><strong>${pending.length} <small>项</small></strong>
      <small class="${failures?'danger':''}">${failures?failures+' 项失败':'暂无失败任务'}</small></div>
    </section>
    ${s.freeBytes <= s.reserveBytes + (s.reservedBytes || 0) ? hint('服务器剩余空间已被预留，请检查容量后再上传游戏。') : ''}
    ${missing ? hint(`${missing} 份存档文件不可用，请检查数据目录或还原备份。`) : ''}
    ${records.length + state.games.length > 0 && backupReminder(s) ? hint(backupReminder(s)) : ''}
    <div class="overviewGrid">
      <section class="box">${panelHead('最近备份','saves')}
        ${records.slice(0,5).map(r=>btn('history:'+r.id,
          artwork(byTitle(r.titleId))+`<div class="grow">
            <b>${esc(gameName(r))}<small>v${Number(r.version)}</small></b>
            <small>${esc(player(r.profileId))} · ${esc(r.note || source(r))}</small>
          </div><time>${time(r.createdAt)}</time>${icon('right',17)}`,'recent')).join('') ||
          empty('还没有存档备份') + btn(state.profiles.length?'addSave':'newPlayer',state.profiles.length?'上传第一份存档':'新建玩家档案','link','plus')}
      </section>
      <div class="sideBoxes"><section class="box">${panelHead('传输任务','tasks')}
        <div id="jobs">${jobRows(true)}</div></section>
        <section class="box">${panelHead('我的设备','devices')}
          ${known.slice(0,4).map(d=>deviceRow(d,false)).join('') || empty('还没有配对的 Switch')+btn('pair','添加 Switch','link','plus')}
        </section>
      </div>
    </div>`;
}
function search() {
  return `<label class="search">${icon('search',18)}
    <input type="search" aria-label="搜索游戏" placeholder="搜索游戏名称或 Title ID"
      id="query" value="${esc(filters.query)}"></label>`;
}
function filter(id,label,items) {
  return `<select id="${id}" aria-label="${label}" data-filter>${options([['',label],...items],filters[id])}</select>`;
}
function saveLibrary() {
  return `<div class="filters">${search()}
    ${filter('profile','所有玩家',state.profiles.map(p=>[p.id,player(p.id)]))}
    ${filter('source','全部来源',[['web','网页上传'],...state.devices.map(d=>[d.id,device(d.id)])])}
    ${filters.trash?badge('回收站 · 保留 30 天','amber'):filter('kind','全部版本',[['star','仅收藏'],['protected','恢复点'],['external','外部导入']])}
    </div><div id="saveRows" class="box tableBox"></div>`;
}
const download = (s,cls='iconBtn') => s.available===false ? badge('文件缺失','amber') :
  `<a class="${cls}" href="${base}/saves/${pathId(s.id)}/archive" download title="下载存档 ZIP" aria-label="下载 v${Number(s.version)} 存档 ZIP">
    ${icon('download')}${cls==='secondary'?'下载':''}</a>`;
function updateSaveTable() {
  const rows = state.saves.filter(s =>
    !!s.deleted === !!filters.trash && matches(s) &&
    (!filters.profile || s.profileId === filters.profile) &&
    (!filters.source || (s.deviceId || 'web') === filters.source) &&
    (!filters.kind || (filters.kind==='star'?s.favorite:s[filters.kind])));
  $('#saveRows').innerHTML = !rows.length ? empty(filters.trash?'回收站中没有符合条件的版本':'没有符合条件的存档') :
    `<table><thead><tr><th>游戏 / 备注</th><th>玩家</th><th>版本</th><th>来源</th><th>备份时间</th><th>操作</th></tr></thead><tbody>
      ${rows.map(s=>`<tr>
        <td>${btn((s.deleted?'details:':'history:')+s.id,
          artwork(byTitle(s.titleId))+`<div><b>${esc(gameName(s))}</b>
          <small>${esc(s.note || '未填写备注')}</small><small>${esc(s.titleId)}</small></div>`,'rowName')}</td>
        <td>${esc(player(s.profileId))}</td>
        <td>v${Number(s.version)} ${s.protected?badge('恢复点'):''}<small>${bytes(s.size)}</small></td>
        <td>${esc(source(s))}</td><td>${time(s.createdAt)}</td>
        <td>${s.deleted ? btn('recover:'+s.id,'恢复','link','reset') :
          tool('favorite:'+s.id,'star',s.favorite?'取消收藏':'收藏',s.favorite?'favorite':'')+
          tool('editNote:'+s.id,'edit','编辑备注')+download(s)+tool('trash:'+s.id,'trash','移入回收站')}</td></tr>`).join('')}
    </tbody></table>`;
}
function historyBox(s) {
  const rows = versions().filter(v => v.titleId === s.titleId && v.profileId === s.profileId && v.saveType === s.saveType)
    .sort((a,b)=>b.version-a.version);
  box('版本历史',`<div class="recent versionHead">${artwork(byTitle(s.titleId))}
    <div class="grow"><b>${esc(gameName(s))} · ${esc(player(s.profileId))}</b>
    <small>${esc(s.titleId)} · ${rows.length} 个版本</small></div></div>
    ${rows.map(v=>`<div class="version"><b class="versionId">v${Number(v.version)}</b>
      <div class="grow"><b>${esc(v.note || '未填写备注')} ${v.favorite?icon('star',15):''}</b>
        <small>${time(v.createdAt)} · ${esc(source(v))} · ${bytes(v.size)}</small>
      </div>${tool('details:'+v.id,'info','版本详情')}${download(v,'secondary')}</div>`).join('')}`,
      '',null,{wide:true,extra:btn('addSave:'+s.id,'上传新版本','primary','cloud')});
}
function saveDetails(s) {
  box('版本详情',facts([
    ['游戏',gameName(s)],['Title ID',s.titleId],['游戏版本',s.gameVersion||'未知'],
    ['玩家',player(s.profileId)],['类型',s.saveType==='account'?'玩家存档':s.saveType],
    ['存档版本','v'+s.version],['备注',s.note || '—'],['来源',source(s)],
    ['时间',time(s.createdAt,true)],['大小',bytes(s.size)],['SHA-256',s.archiveSha256],
  ]),'',null,{extra:s.deleted?'':btn('history:'+s.id,'返回版本历史','link')});
}
function importSave(previous) {
  if (!state.profiles.length) {
    return confirmBox('先创建玩家档案','每份存档都需要归属到一个玩家。','新建玩家',()=>editName('profiles',null,true),false);
  }
  box('上传存档',picker('选择或拖入 ZIP 存档','.zip','最大 512 MiB，解压后不超过 1 GiB')+
    hint('先预览文件和游戏信息，再选择玩家并确认保存。'),'预览存档',async()=>{
      const file = pickName();
      if (!file || !/\.zip$/i.test(file.name) || !file.size || file.size > 512*MiB)
        throw Error('请选择有效的 ZIP 文件，最大 512 MiB。');
      const form = new FormData();
      form.append('file',file);
      const data = await request('/save-previews','POST',form,{timeout:300000});
      if (previous?.titleId && !data.external && previous.titleId !== data.titleId)
        throw Error('这个文件属于其他游戏。请返回存档库选择正确的游戏。');
      preview(data,previous);
    });
}
function preview(data,previous) {
  const idempotency = key(), files = data.files || [], dirs = data.emptyDirs || [];
  const titleId = data.titleId || previous?.titleId || '';
  const existing = [...state.games,...state.saves].find(g=> g.titleId===titleId && g.title);
  const fromHistory = !!previous?.titleId;
  const locked = fromHistory || !data.external;
  const list = [
    ...dirs.map(dir=>[dir+'/','空目录']),
    ...files.map(f=>[f.path,bytes(f.size)]),
  ].sort(([a],[b])=>a.localeCompare(b));
  box('确认存档归属',`
    ${data.external?hint('外部导入。请核对目录，手动指定游戏和玩家。游戏能否读取需在主机上确认。'):badge('ZIP v1 校验通过')}
    <p>玩家存档 · ${files.length} 个文件 · ${dirs.length} 个空目录 · ${bytes(data.size)}</p>
    <details open><summary>查看文件目录</summary><div class="previewTree">
      ${list.map(([path,size])=>`<div><code>${esc(path)}</code><small>${size}</small></div>`).join('')}
    </div></details>
    ${field('Title ID','titleId',titleId,`required pattern="[A-Fa-f0-9]{16}" maxlength="16" placeholder="16 位十六进制字符" ${locked?'readonly':''}`)}
    ${field('游戏名称','title',previous?.title || existing?.title || '','maxlength="96" placeholder="可选，未填写时显示 Title ID"')}
    <label>玩家档案<select id="profileId" required ${fromHistory?'disabled':''}>
      ${options([['','请选择玩家'], ...state.profiles.map(p=>[p.id,player(p.id)])],previous?.profileId)}</select></label>
    ${field('存档备注','note',data.note || '','maxlength="512"')}
    <small>游戏版本 ${esc(data.gameVersion || '未知')} · 上传会新增版本，已有进度保留。</small>`,
    '添加新版本',async()=>{
      const id = $('#titleId').value.trim().toUpperCase();
      if (id !== $('#titleId').defaultValue && locked) throw Error('游戏标识已变化，请重新预览。');
      const record = await request('/save-previews/'+pathId(data.id)+'/commit','POST',{
        titleId:id, profileId:fromHistory ? previous.profileId : $('#profileId').value,
        title:$('#title').value.trim() || id, note:$('#note').value.trim(),
      },{headers:{'Idempotency-Key':idempotency},timeout:300000});
      page = 'saves';
      history.pushState(null,'','#saves');
      filters = {};
      await changed(`已为 ${player(record.profileId)} 添加 v${record.version}`);
    },{wide:true});
}
function saveAction(action,s) {
  const path = '/saves/'+pathId(s.id);
  if (action === 'history') return historyBox(s);
  if (action === 'details') return saveDetails(s);
  if (action === 'favorite') return request(path,'PATCH',{favorite:!s.favorite}).then(()=>changed());
  if (action === 'editNote') return box('编辑备注',field('存档 v'+s.version,'note',s.note,'maxlength="512"'),
    '保存',async()=>{await request(path,'PATCH',{note:$('#note').value.trim()}); await changed('已保存备注');});
  if (action === 'recover') return request(path+'/recover','POST').then(()=>changed('存档已恢复到原版本'));
  if (s.favorite) return toast('请先取消收藏。');
  if (s.protected) return toast('此版本为导入前的恢复点，需要保留。');
  confirmBox('移入回收站？',`${player(s.profileId)} · ${gameName(s)} v${s.version} 将保留 30 天。`,
    '移入回收站',async()=>{await request(path,'DELETE'); await changed('已移入回收站');});
}
function gameLibrary() {
  return `<div class="filters">${search()}${filter('state','全部状态',[['published','已上架'],['pending','未上架']])}
    <span class="muted" id="gameCount"></span></div>
    <div id="gameCards" class="libraryGrid"></div>`;
}
function gameStatus(g) {
  if (g.available === false) return badge('文件缺失','amber');
  if (g.published) return badge('已上架');
  if (!g.verified) return badge('待核验','amber');
  return badge('待上架','gray');
}
const nszLimit = 'NSZ 暂支持带 .cnmt.xml 清单的整流压缩本体，用于摘要校验与传输。主机安装兼容性仍待核验。';
function updateGameCards() {
  const games = state.games.filter(g=>matches(g) && (!filters.state || !!g.published === (filters.state==='published')));
  $('#gameCount').textContent = `共 ${games.length} 项`;
  $('#gameCards').innerHTML = games.map(g=>btn('game:'+g.id,
    artwork(g,'cover')+`<div><b>${esc(gameName(g))}</b>${gameStatus(g)}</div>
    <small>${esc(g.titleId || '未识别 Title ID')}</small>
    <small>${esc(g.version || '未知版本')} · ${bytes(g.size)} · ${esc(g.format || '格式未知')}</small>`,'gameCard')).join('') ||
    empty(state.games.length?'没有符合条件的游戏':'还没有游戏，请上传有权使用的游戏包');
}
function gameDialog(g) {
  const publish = g.published || (g.verified && g.available !== false);
  const path = '/games/'+pathId(g.id);
  box('游戏详情',artwork(g,'banner')+`<div class="between"><p class="lead">${esc(gameName(g))}</p>${gameStatus(g)}</div>`+
    facts([['Title ID',g.titleId || '未识别'],['展示版本',g.version || '未填写'],
      ['系统内容版本',g.verified ? g.contentVersion : '未核实'],
      ['文件',`${g.format || '未知格式'} · ${bytes(g.size)}`],['上传时间',time(g.createdAt,true)],
      ['传输校验',g.available===false?'文件不可用':'上传时 SHA-256 一致'],['SHA-256',g.sha256]])+
    (g.reason ? hint(g.reason) : '')+(g.format==='NSZ'?hint(nszLimit):'')+
    btn('editGame:'+g.id,'编辑信息与封面','link','edit'),
    publish?(g.published?'下架游戏':'确认上架'):'',async()=>{
      await request(path,'PATCH',{published:!g.published});
      await changed(g.published?'已下架，已安装的游戏和存档不受影响':'已上架，主机可以刷新游戏库');
    },{danger:!!g.published});
}
// 将用户选择的封面规范化到主机解码上限，并移除照片中的位置等附加信息。
async function resizeCover(file) {
  if (!file) return;
  if (!['image/png','image/jpeg'].includes(file.type) || file.size > 4*MiB)
    throw Error('请选择 4 MiB 以内的 PNG 或 JPEG 图片。');
  const head = new Uint8Array(await file.slice(0,8).arrayBuffer());
  const png = head[0]===137 && head[1]===80 && head[2]===78 && head[3]===71;
  if (!png && !(head[0]===255 && head[1]===216 && head[2]===255))
    throw Error('无法识别图片内容，请选择 PNG 或 JPEG 封面。');
  const bitmap = await createImageBitmap(file).catch(()=>null);
  if (!bitmap) throw Error('无法读取封面，请换一张 PNG 或 JPEG 图片。');
  try {
    const canvas = document.createElement('canvas');
    for (const limit of [1280,960]) {
      const ratio = Math.min(1,limit / Math.max(bitmap.width,bitmap.height));
      canvas.width = Math.max(1,Math.round(bitmap.width*ratio));
      canvas.height = Math.max(1,Math.round(bitmap.height*ratio));
      const ctx = canvas.getContext('2d');
      ctx.imageSmoothingQuality = 'high';
      ctx.drawImage(bitmap,0,0,canvas.width,canvas.height);
      const blob = await new Promise(resolve=>canvas.toBlob(resolve,png?'image/png':'image/jpeg',0.92));
      if (blob && blob.size<=4*MiB) return blob;
    }
    throw Error('封面转换失败，请换一张较小的图片。');
  } finally { bitmap.close(); }
}
function editGame(g) {
  const path = '/games/'+pathId(g.id);
  box('编辑游戏',field('名称','title',g.title,'required maxlength="96"')+
    field('Title ID','titleId',g.titleId,`pattern="[0-9a-fA-F]{16}" maxlength="16" ${g.verified?'readonly':''}`)+
    field('展示版本','version',g.version,'maxlength="40"')+
    picker('替换封面（可选）','image/png,image/jpeg','PNG 或 JPEG，最大 4 MiB。自动等比缩至最长边不超过 1280 像素')+
    (g.verified?'':hint('补充名称和版本便于整理。包的安装兼容性仍需独立核实。')),'保存',async()=>{
      const metadata = {
        title:$('#title').value.trim(),titleId:$('#titleId').value.toUpperCase(),version:$('#version').value.trim(),
      };
      const image = await resizeCover(pickName());
      await request(path,'PATCH',metadata);
      if (image) {
        try { await request(path+'/cover','PUT',image); }
        catch (error) {
          await refresh();
          throw Error(`信息已保存，替换封面失败。${error.message}`);
        }
      }
      await changed('已更新游戏信息');
    });
}
async function chooseGame(task) {
  const s = await request('/settings');
  if (!state) return;
  const available = Math.max(0,s.freeBytes-s.reserveBytes-s.reservedBytes);
  box(task?'继续上传':'上传游戏',
    (task?facts([['原件',task.name],['已保留',bytes(task.offset)+' / '+bytes(task.size)],['SHA-256',task.sha256]]):'')+
    picker(task?'选择或拖入原文件':'选择或拖入 NSP 或 NSZ 游戏包','.nsp,.nsz,.bin',
      task?'将重新核对整个文件的内容':'也接受仅用于传输测试的 BIN 文件')+
    '<p id="fileCheck" role="status"></p>'+
    `<p class="muted">可用于新任务的空间 ${bytes(available)}，已扣除存档和其他任务的预留空间。</p>`+
    hint('浏览器会先计算文件摘要。上传时可切换管理页面，关闭浏览器后可重新选择原文件继续。')+
    (!task || /\.nsz$/i.test(task.name) ? '<small>'+nszLimit+'</small>' : ''),
    task?'继续上传':'开始上传',()=>{
      uploads.start(pickName(),task,s);
      navigate('tasks');
    });
  $('#filePick').addEventListener('change', async () => {
    const file = pickName();
    const out = $('#fileCheck');
    if (!file) {out.textContent='';return;}
    out.className = 'danger';
    if (task && file.size !== task.size) {out.textContent='大小与原件不符，请重新选择。';return;}
    if (!task && file.size > available) {out.textContent='空间不足，仍缺 '+bytes(file.size-available)+'。';return;}
    if (!file.size || file.size > 1024**4) {out.textContent='请选择非空文件，单文件最大 1 TiB。';return;}
    const name = task?.name || file.name;
    if (!/\.(nsp|nsz|bin)$/i.test(name)) {out.textContent='请选择 NSP、NSZ 或传输测试用 BIN 文件。';return;}
    if (/\.bin$/i.test(name)) {
      out.className='muted';
      out.textContent='BIN 文件仅供验证传输，不可上架。';
      return;
    }
    out.textContent='正在读取文件头…';
    try {
      const magic = await file.slice(0,4).text();
      if (pickName() !== file) return;
      if (magic !== 'PFS0') {out.textContent='未识别 PFS0 文件头，上传后不可上架。';return;}
      out.className='muted';
      out.textContent='已识别 PFS0 文件头，包内清单和完整性将在上传后检查。';
    } catch {out.textContent='读取文件失败，请重新选择。';}
  });
}

const taskLabels = {upload:'文件上传',download:'下载',install:'安装',restore:'恢复',backup:'备份'};
const statusLabels = {
  paused:'已暂停', active:'传输中', checking:'校验中', done:'已完成', failed:'失败',
  canceled:'已取消',pending:'待处理',hashing:'读取并校验中',creating:'创建任务中',reconnecting:'重新连接中',
};
function taskControls(t) {
  if (t.kind !== 'upload') return '';
  if (t.status === 'done') return t.gameId ? btn('game:'+t.gameId,'查看游戏','link') : '';
  if (['creating','checking','canceled'].includes(t.status)) return '';
  const local = !!t.file;
  const action = local
    ? (['active','hashing','reconnecting'].includes(t.status)
      ? btn('pause:'+t.id,'暂停','secondary','pause')
      : btn('resume:'+t.id,t.status==='failed'?'重试':'继续','secondary','play'))
    : btn('reselect:'+t.id,'选择原文件继续','secondary','upload');
  return action+tool('cancel:'+t.id,'cross','取消传输');
}
function jobRow(t, compact) {
  const localHash = t.status === 'hashing';
  const count = localHash ? t.hashed : t.offset;
  const remaining = Math.max(0,t.size-count);
  const stale = t.kind === 'download' && t.stale;
  const rate = !stale && t.status === 'active' && t.speed > 0 && (!t.remote || Date.now()-Date.parse(t.updatedAt)<30000) ? t.speed : 0;
  const pct = t.size > 0 ? Math.floor(count / t.size * 1000) / 10 : 0;
  const pending = incomplete(t);
  const choose = t.kind==='upload' && t.remote && ['active','paused','pending'].includes(t.status);
  const showExpiry = !compact && pending && t.expiresAt && !t.temporary;
  const label = stale ? '状态待更新' : choose ? (rate ? '近期有传输' : '可续传') : statusLabels[t.status] || '状态未知';
  const grade = t.status === 'failed' ? 'red' : stale || choose ? 'amber' : ['paused','canceled'].includes(t.status)?'gray':'';
  const action = taskLabels[t.kind] || '设备任务';
  return `<div class="job ${compact?'compact':''}">
    ${compact?'':icon(t.kind==='upload'?'upload':'devices',24)}
    <div class="grow">
      <div class="between"><b title="${esc(t.name)}">${esc(t.name)}</b>${badge(label,grade)}</div>
      ${compact?'':`<small>${action} · ${esc(t.deviceId ? device(t.deviceId) : '网页')}${t.updatedAt?' · '+time(t.updatedAt):''}</small>`}
      ${pending && t.size > 0 ? meter(count,t.size,action) : ''}
      ${t.size > 0 && t.status !== 'canceled' ? `<small>${localHash?'准备进度 ':''}${bytes(count)} / ${bytes(t.size)}　${pct}%
        ${rate?` · ${bytes(rate)}/秒 · ${duration(remaining/rate)}`:''}</small>`:''}
      ${showExpiry?`<small>${time(t.expiresAt,true)} 到期 · 剩余 ${bytes(t.size-t.offset)}</small>`:''}
      ${stale?`<small>上次上报为${statusLabels[t.status]}，请在主机确认最新进度。</small>`:''}
      ${t.message?`<small class="jobNote ${t.status==='failed'?'danger':''}">${esc(t.message)}</small>`:''}
      ${!compact && !t.temporary?`<div class="taskRef"><small class="taskId">任务号 ${esc(t.id)}</small>${btn('taskLog:'+t.id,'查看日志','link')}</div>`:''}
    </div>
    <div class="jobBtns">${taskControls(t)}</div>
  </div>`;
}
function jobRows(compact) {
  let list = jobs();
  if (compact) list = list.filter(incomplete).sort((a,b)=>Number(b.status==='failed')-Number(a.status==='failed')).slice(0,2);
  if (!compact && filters.task) list = list.filter(t=>filters.task==='pending'?incomplete(t):t.status===filters.task);
  return list.map(t=>jobRow(t,compact)).join('') || empty(compact?'没有进行中的任务':'没有符合条件的任务');
}
function taskList() {
  return `<div class="filters">${filter('task','全部任务',[['pending','未完成'],['failed','失败'],['done','已完成'],['canceled','已取消']])}
    <span class="muted">关闭浏览器后，请选择原文件继续。主机任务由 Switch 控制。</span></div>
    <div id="jobs" class="box">${jobRows(false)}</div>`;
}
function renderJobs() {
  const block = $('#jobs');
  if (!state || !block) return;
  const act = block.contains(document.activeElement) ? document.activeElement.dataset.act : null;
  block.innerHTML = jobRows(page==='home');
  if (act) $(`[data-act="${CSS.escape(act)}"]`,block)?.focus({preventScroll:true});
}

// 进度更新不能替换尚在按下状态的按钮。
let pendingFrame, pointerDown = false;
function scheduleJobs() {
  if (pendingFrame) return;
  pendingFrame = setTimeout(()=>{
    pendingFrame = null;
    if (pointerDown) return scheduleJobs();
    renderJobs();
  },100);
}

function deviceRow(d, edit=true) {
  const names = state.profiles.filter(p=>p.deviceIds?.includes(d.id)).map(p=>player(p.id));
  const recent = Date.now()-Date.parse(d.lastSeen) < 90000 && !d.revoked;
  return `<div class="deviceRow">${icon('pad',25)}
    <div class="grow"><b>${esc(device(d.id))}</b>
      <small>${esc(d.revoked?'已停止访问':names.join('、') || '尚未授权玩家档案')} · ${time(d.lastSeen)}</small>
    </div>
    ${badge(d.revoked?'已撤销':recent?'近期在线':'离线',recent?'':'gray')}
    ${edit && !d.revoked ? `<div class="actions">${tool('renameDevice:'+d.id,'edit','修改设备名称')}
      ${btn('revoke:'+d.id,'撤销授权','secondary danger')}</div>` : ''}
  </div>`;
}
function devicePage() {
  return `<section class="box spaced"><h3>已配对设备</h3>
    ${state.devices.map(d=>deviceRow(d)).join('') || empty('点击「添加 Switch」获取配对码')}</section>
    <section class="box spaced"><h3>玩家档案</h3>
      ${state.profiles.map((p,index)=>{
        const allowed = state.devices.filter(d=>!d.revoked && p.deviceIds?.includes(d.id));
        const count = versions().filter(v=>v.profileId===p.id).length;
        return `<div class="deviceRow">
          <span class="avatar p${index%2}">${esc(Array.from(p.name)[0])}</span>
          <div class="grow"><b>${esc(player(p.id))}</b><small>${count} 个版本 · ${allowed.length} 台设备有权访问</small></div>
          <div class="actions">${tool('renameProfile:'+p.id,'edit','修改玩家名称')}${btn('access:'+p.id,'管理权限','secondary','shield')}</div>
        </div>`;
      }).join('') || empty('添加玩家后即可保存进度')}</section>`;
}
async function pair() {
  const result = await request('/pairing-codes','POST');
  if (!state) return;
  box('添加 Switch',`<p>请在主机的服务器设置中核对地址和证书指纹，确认一致后输入一次性配对码。</p>
    <strong class="code">${esc(result.code)}</strong>
    <p class="muted">${time(result.expiresAt,true)} 前有效，输错 5 次失效。</p>`+
    facts([['服务器',location.hostname],['端口',location.port || '443'],['证书指纹',fingerprint()]])+
    hint('配对后请在玩家档案下点“管理权限”，再到 Switch 选择对应档案。'),
    '配对后刷新',()=>refresh());
}
function editName(kind, item, nextImport=false) {
  const name = kind==='profiles' ? '玩家' : '设备';
  box(item?'修改'+name+'名称':'新建玩家',field(name+'名称','name',item?.name || '','required maxlength="60"')+
    (item?'':hint('新档案默认仅管理员可见。配对后可在“管理权限”中授权 Switch。')),
    item?'保存':'创建档案',async()=>{
      const result = await request('/'+kind+(item?'/'+pathId(item.id):''),item?'PATCH':'POST',{name:$('#name').value.trim()});
      await changed(item?'名称已更新':'已创建玩家档案');
      if (nextImport && state) importSave({profileId:result.id});
    });
}
function access(p) {
  const devices = state.devices.filter(d=>!d.revoked);
  box('管理权限',`<p class="lead">${esc(player(p.id))}</p>`+
    hint('授权后，设备可读取和添加这个玩家的存档。撤销会解除该设备上的绑定，保留已有历史。')+
    (devices.map(d=>{
      const grant = p.deviceIds?.includes(d.id);
      return `<div class="deviceRow"><div class="grow"><b>${esc(device(d.id))}</b>
        <small>${time(d.lastSeen)}</small></div>
        ${btn((grant?'deny:':'allow:')+p.id+':'+d.id,grant?'取消授权':'授权访问',grant?'secondary danger':'secondary')}</div>`;
    }).join('') || empty('请先添加 Switch')));
}
function accessChange(profileId,deviceId,grant) {
  const path = '/profiles/'+pathId(profileId)+'/devices/'+pathId(deviceId);
  const label = grant?'授权访问':'取消授权';
  const text = grant ? `允许 ${device(deviceId)} 读取和备份 ${player(profileId)} 的存档？` :
    `解除 ${device(deviceId)} 与 ${player(profileId)} 的绑定并停止访问？已有存档保留。`;
  confirmBox(label,text,label,async()=>{
    await request(path,grant?'PUT':'DELETE');
    await refresh();
    if (state) access(find('profiles',profileId));
  },!grant);
}
function settingsPage() {
  const s = state.settings;
  const audit = filters.audit ??= {term:'',pages:['']};
  return `<section class="box spaced"><div class="boxTitle"><h3>${esc(s.name)}</h3>
    ${btn('configure','编辑设置','secondary','edit')}</div>
    ${facts([
      ['运行版本',`${s.os} · ${s.version}`],['访问地址',location.origin],['证书指纹',fingerprint()],
      ['数据目录',s.dataDir],['磁盘可用 / 总计',bytes(s.freeBytes)+' / '+bytes(s.totalBytes)],
      ['游戏 / 存档',bytes(s.gameBytes)+' / '+bytes(s.saveBytes)],
      ['临时上传 / 待写入',bytes(s.uploadBytes)+' / '+bytes(s.reservedBytes)],
      ['存档预留',bytes(s.reserveBytes)],['未完成上传保留','7 天'],['回收站保留','30 天'],
      ['最近停服备份',time(s.lastBackupAt,true)],['备份提醒间隔',s.backupDays+' 天'],
    ])}
    ${backupReminder(s) ? hint(backupReminder(s)) : ''}
    <p class="muted">配置数据目录、停服备份和还原时请使用随附的部署工具。</p>
    ${btn('logout','退出登录','secondary','logout')}</section>
    <section class="box" id="auditPanel"><div class="boxTitle"><h3>操作日志</h3>
      <label class="search">${icon('search',18)}<input type="search" id="logSearch" placeholder="查找任务号、操作或状态码" aria-label="搜索日志" autocomplete="off" maxlength="128" value="${esc(audit.term)}"></label></div>
      <div id="auditResults">${logs(audit)}</div>
    </section>`;
}
function logs(audit) {
  if (audit.error) return empty(audit.error) + btn('retryLogs','重新查询','link','reset');
  if (!audit.result) return '<p class="muted" role="status">正在查询操作日志…</p>';
  const {items,next} = audit.result;
  const n = audit.pages.length;
  const pages = `<div class="between auditNav"><small role="status">第 ${n} 页 · 本页 ${items.length} 条</small>
    <div class="actions">${btn('prevLogs','上一页','link','left',n>1?'':'disabled')}
    ${btn('nextLogs','下一页','link','right',next?'':'disabled')}</div></div>`;
  if (!items.length) return pages + empty(audit.term?'没有匹配的日志':'没有更多日志');
  return pages + `<div class="tableBox" id="logRows"><table><thead><tr><th>时间</th><th>身份</th><th>操作</th><th>HTTP</th><th>请求编号</th></tr></thead>
    <tbody>${items.map(l=>`<tr><td>${time(l.createdAt,true)}</td>
    <td title="${esc(l.actor)}">${esc(l.actor==='admin'?'管理员':l.actor==='guest'?'访客':device(l.actor))}</td>
    <td>${esc(l.action)}</td><td>${badge(l.status,l.status>=400?'red':'')}</td><td>${esc(l.requestId)}</td></tr>`).join('')}</tbody></table></div>`;
}
let logTimer, logController;
function stopLogSearch() {
  clearTimeout(logTimer);
  logController?.abort();
  logController = null;
}
function loadLogs(pages, delay=0) {
  stopLogSearch();
  const audit = filters.audit;
  const controller = logController = new AbortController();
  const params = new URLSearchParams({q:audit.term.trim(),limit:'50'});
  if (pages.at(-1)) params.set('before',pages.at(-1));
  Object.assign(audit,{pages,result:null,error:''});
  $('#auditResults').innerHTML = logs(audit);
  logTimer = setTimeout(async()=>{
    try {
      const result = await request('/logs?'+params,'GET',null,{signal:controller.signal});
      if (!Array.isArray(result?.items)) throw Error('日志接口版本不匹配，请检查服务端版本。');
      if (!controller.signal.aborted) audit.result = result;
    } catch (error) {
      if (!controller.signal.aborted) audit.error = error.message;
    } finally {
      if (!controller.signal.aborted && filters.audit===audit && page==='settings')
        $('#auditResults').innerHTML = logs(audit);
    }
  },delay);
}
function configure() {
  const s = state.settings;
  box('编辑设置',field('服务器名称','name',s.name,'required maxlength="60"')+
    field('存档预留空间（MiB）','reserve',s.reserveBytes/MiB,'type="number" required min="0" max="1048576" step="any"')+
    field('备份提醒间隔（天）','days',s.backupDays,'type="number" required min="1" max="365"')+
    hint('上传游戏时将为存档预留指定空间。备份到期后概览会显示提醒，请使用部署工具完成备份。'),'保存',async()=>{
      await request('/settings','PATCH',{
        name:$('#name').value.trim(),reserveBytes:Math.round(Number($('#reserve').value)*MiB),backupDays:Number($('#days').value),
      });
      await changed('设置已更新');
    });
}
function changePassword() {
  box('修改管理员密码',
    field('当前密码','password','','type="password" autocomplete="current-password" required')+
    field('新密码（至少 8 个字符）','newPassword','','type="password" autocomplete="new-password" required minlength="8"')+
    field('再次输入新密码','repeatPassword','','type="password" autocomplete="new-password" required minlength="8"')+
    hint('所有浏览器会话将退出，正在上传的文件可在重新登录后续传。已配对设备保留。'),'确认修改',async()=>{
      const newPassword = $('#newPassword').value;
      if (newPassword !== $('#repeatPassword').value) throw Error('两次输入的新密码不一致。');
      await request('/password','POST',{password:$('#password').value,newPassword},{allow401:true});
      login('密码已更新，请使用新密码登录。');
    });
}
async function act(command) {
  const [action,id,other] = command.split(':');
  if (action === 'close') return closeBox();
  if (action === 'refresh') return refresh();
  if (!state) return;
  switch (action) {
    case 'go': return navigate(id);
    case 'taskLog': return navigate('settings',true,id);
    case 'retryLogs': return loadLogs(filters.audit.pages);
    case 'nextLogs': return loadLogs([...filters.audit.pages,filters.audit.result.next]);
    case 'prevLogs': return loadLogs(filters.audit.pages.slice(0,-1));
    case 'logout': return jobs().some(j=>j.file && incomplete(j))
      ? confirmBox('退出登录？','本次传输将停止。已确认的进度会保留，重新登录后可选回原文件。','退出登录',logout,false)
      : logout();
    case 'addSave': return importSave(id?find('saves',id):null);
    case 'trashView': filters = {trash:!filters.trash}; return render(true);
    case 'history': case 'details': case 'favorite': case 'editNote': case 'trash': case 'recover':
      return saveAction(action,find('saves',id));
    case 'addGame': return chooseGame();
    case 'reselect': return chooseGame(jobs().find(t=>t.id===id));
    case 'pause': return uploads.pause(id);
    case 'resume': return uploads.resume(id);
    case 'cancel': {
      const task = jobs().find(t=>t.id===id);
      uploads.pause(id);
      return confirmBox('取消传输？',`将清除 ${task.name} 未完成的上传进度，源文件不受影响。`,
        '取消传输',async()=>{await uploads.cancel(task);await changed('传输已取消');});
    }
    case 'game':
      if (!find('games',id)) await refresh();
      if (!state || !find('games',id)) return toast('找不到游戏，请刷新列表。');
      return gameDialog(find('games',id));
    case 'editGame': return editGame(find('games',id));
    case 'newPlayer': return editName('profiles');
    case 'renameProfile': return editName('profiles',find('profiles',id));
    case 'renameDevice': return editName('devices',find('devices',id));
    case 'access': return access(find('profiles',id));
    case 'allow': case 'deny': return accessChange(id,other,action==='allow');
    case 'pair': return pair();
    case 'revoke': return confirmBox('撤销设备授权？',`${device(id)} 将无法继续访问服务器。存档历史保留，恢复访问需要重新配对。`,
      '撤销授权',async()=>{await request('/devices/'+pathId(id),'DELETE'); await changed('设备授权已撤销');});
    case 'configure': return configure();
    case 'password': return changePassword();
  }
}

document.addEventListener('click', async event => {
  const button = event.target.closest('[data-act]');
  if (!button || button.disabled) return;
  button.disabled = true;
  try { await act(button.dataset.act); }
  catch (error) { report(error); }
  finally { button.disabled = false; }
});
document.addEventListener('pointerdown',e=>{pointerDown = !!e.target.closest('#jobs button');});
for (const event of ['pointerup','pointercancel','blur']) window.addEventListener(event,()=>{pointerDown=false;});
root.addEventListener('input', e => {
  if (e.target.id === 'logSearch') {
    filters.audit.term = e.target.value;
    loadLogs([''],250);
    return;
  }
  if (e.target.id !== 'query') return;
  filters.query = e.target.value;
  (page==='games' ? updateGameCards : updateSaveTable)();
});
root.addEventListener('change', e => {
  if (!e.target.hasAttribute('data-filter')) return;
  filters[e.target.id] = e.target.value;
  ({games:updateGameCards,saves:updateSaveTable,tasks:renderJobs})[page]();
});
window.addEventListener('popstate',()=>{closeBox();navigate(location.hash.slice(1));});
window.addEventListener('session-expired',()=>{if (state) login('登录已过期，请重新登录。');});
window.addEventListener('uploads-changed',scheduleJobs);
window.addEventListener('upload-error',()=>{if (state) refresh(true);});
window.addEventListener('upload-complete',event=>{
  if (!state) return;
  toast(event.detail.verified ? '上传完成，已通过校验' : '传输完成，安装兼容性待核验');
  refresh(true);
});
window.addEventListener('online',()=>{if (state) refresh(true);});
setInterval(()=>{
  if (!state || connecting || modal.open || document.hidden || pointerDown) return;
  if (['home','tasks','devices'].includes(page) && !['INPUT','SELECT'].includes(document.activeElement?.tagName))
    refresh(true);
},8000);
page = Object.hasOwn(sections,location.hash.slice(1)) ? location.hash.slice(1) : 'home';
refresh();
