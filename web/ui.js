export const $ = (selector, parent = document) => parent.querySelector(selector);
export const esc = value => String(value ?? '').replace(/[&<>"']/g, c =>
  ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'}[c]));

export const MiB = 1024 ** 2;
export function bytes(value) {
  const n = Number(value);
  if (!Number.isFinite(n) || n < 0) return '未知';
  const i = Math.min(5, Math.floor(Math.log2(Math.max(1, n)) / 10));
  return `${+(n / (1024 ** i)).toFixed(2)} ${['B','KiB','MiB','GiB','TiB','PiB'][i]}`;
}
export function time(utc, full = false) {
  const date = new Date(utc);
  if (!utc || !Number.isFinite(+date) || date.getFullYear() < 1970) return '暂无记录';
  return date.toLocaleString('zh-CN', {
    year: full || date.getFullYear() !== new Date().getFullYear() ? 'numeric' : undefined,
    month: '2-digit', day: '2-digit', hour:'2-digit', minute:'2-digit', hour12:false,
    second: full ? '2-digit' : undefined,
  });
}
export function duration(seconds) {
  if (!Number.isFinite(seconds) || seconds <= 0) return '';
  if (seconds < 60) return `约 ${Math.ceil(seconds)} 秒`;
  if (seconds < 3600) return `约 ${Math.ceil(seconds / 60)} 分钟`;
  return `约 ${(seconds / 3600).toFixed(1)} 小时`;
}
export const empty = label => `<div class="empty">${icon('info')}${esc(label)}</div>`;
export const badge = (label, cls='') => `<span class="pill ${cls}">${esc(label)}</span>`;
export const facts = rows => `<dl>${rows.map(([key, value]) =>
  `<div><dt>${esc(key)}</dt><dd>${esc(value)}</dd></div>`).join('')}</dl>`;
export const meter = (value, max, label) =>
  `<progress aria-label="${esc(label)}" max="${Number(max) || 1}" value="${Number(value) || 0}"></progress>`;
export const btn = (act, label, cls='secondary', symbol='', attrs='') =>
  `<button type="button" data-act="${esc(act)}" class="${cls}" ${attrs}>${symbol ? icon(symbol) : ''}${label}</button>`;
export const tool = (act, symbol, label, cls='') =>
  btn(act, '', 'iconBtn '+cls, symbol, `title="${esc(label)}" aria-label="${esc(label)}"`);
export const options = (list, value='') => list.map(([id, label]) =>
  `<option value="${esc(id)}" ${value === id ? 'selected' : ''}>${esc(label)}</option>`).join('');
export const field = (label, id, value='', attrs='') =>
  `<label>${esc(label)}<input id="${id}" name="${id}" value="${esc(value)}" ${attrs}></label>`;
export const picker = (label, accept, hint) => `<label class="drop">
  ${icon('cloud',30)}<b id="picked">${esc(label)}</b><small>${esc(hint)}</small>
  <input type="file" id="filePick" aria-label="选择文件" accept="${esc(accept)}"></label>`;
export const pickName = () => $('#filePick')?.files[0];

// 服务端返回的封面仅允许本站的绝对路径。
export function artwork(game, cls='thumb') {
  const url = game?.cover || '';
  const source = /^\/(?![\\/])/.test(url) ? `<img alt="" src="${esc(url)}" loading="lazy">` : icon('pad',cls === 'thumb' ? 25 : 50);
  return `<span class="art ${cls}" aria-hidden="true">${source}</span>`;
}

export const modal = $('#modal');
let handler, current, busy = false, toastTimer;
export function toast(message) {
  const el = $('#notice');
  clearTimeout(toastTimer);
  el.textContent = message;
  el.classList.add('show');
  toastTimer = setTimeout(() => el.classList.remove('show'), 4200);
}
export function report(error) {
  const msg = error?.message || String(error);
  const el = modal.open ? $('.error', modal) : $('#loginError');
  if (!el) return toast(msg);
  el.textContent = msg;
  el.scrollIntoView({block:'nearest'});
}
export function closeBox(force=false) {
  if (busy && !force) return;
  busy = false;
  handler = null;
  current = null;
  modal.close();
  modal.replaceChildren();
}
export function box(title, body, submit='', callback=null, opt={}) {
  busy = false;
  handler = callback;
  current = Symbol();
  modal.classList.toggle('wide', !!opt.wide);
  modal.innerHTML = `<div class="modalHead"><h2 id="modalTitle">${esc(title)}</h2>
    ${tool('close','cross','关闭')}</div>
    <form id="dialogForm">
      <div class="modalBody">${body}<p class="error" role="alert"></p></div>
      <div class="modalActions">${opt.extra || ''}
        ${btn('close',submit ? '取消' : '关闭')}
        ${submit ? `<button type="submit" class="${opt.danger ? 'destructive' : 'primary'}">${esc(submit)}</button>` : ''}
      </div>
    </form>`;
  if (!modal.open) modal.showModal();
  $('.modalBody',modal).scrollTop = 0;
  ($('[autofocus], input:not([readonly]), select',modal) || $('.modalActions button',modal))?.focus({preventScroll:true});
}
export const confirmBox = (title, text, action, callback, danger=true) =>
  box(title, `<p>${esc(text)}</p>`, action, callback, {danger});

modal.addEventListener('cancel', e => {
  e.preventDefault();
  closeBox();
});
modal.addEventListener('submit', async e => {
  e.preventDefault();
  if (busy || !handler) return;
  const key = current;
  busy = true;
  const submit = $('button[type="submit"]',modal);
  const label = submit.textContent;
  submit.disabled = true;
  submit.textContent = '处理中…';
  $('.error',modal).textContent = '';
  try {
    await handler(e.target);
    if (current === key) closeBox(true);
  } catch (error) {
    if (current === key) report(error);
  } finally {
    if (current === key) {
      busy = false;
      submit.disabled = false;
      submit.textContent = label;
    }
  }
});
modal.addEventListener('change', e => {
  if (e.target.id !== 'filePick') return;
  const file = pickName();
  $('#picked').textContent = file ? `${file.name} · ${bytes(file.size)}` : '请选择文件';
  $('.error',modal).textContent = '';
});
for (const event of ['dragover', 'drop']) {
  document.addEventListener(event, e => {
    e.preventDefault();
    if (!modal.open || busy || event !== 'drop') return;
    const input = $('#filePick');
    if (!input) return;
    if (e.dataTransfer.files.length !== 1) return report('请一次选择一个文件。');
    input.files = e.dataTransfer.files;
    input.dispatchEvent(new Event('change',{bubbles:true}));
  });
}
