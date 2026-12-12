import {request, pathId, key} from './api.js';
import {MiB, bytes} from './ui.js';
const chunkSize = 8 * MiB;
const runtime = new Map();

function status(job, next, update={}) {
  Object.assign(job, update, {status:next});
  window.dispatchEvent(new Event('uploads-changed'));
}
function checkFile(file, task) {
  if (!file || !file.size || !Number.isSafeInteger(file.size)) throw Error('请选择有效的非空文件。');
  if (task && task.size !== file.size) throw Error('大小与原件不符，请重新选择。');
  if (file.size > 1024 ** 4) throw Error('单文件最大 1 TiB。');
  if (!task && !/\.(nsp|nsz|bin)$/i.test(file.name)) throw Error('请选择 NSP 或 NSZ 文件，或仅用于传输测试的 BIN 文件。');
}
function hash(job, signal) {
  return new Promise((resolve,reject) => {
    const worker = new Worker('/hash-worker.js');
    function finish(error,sha256) {
      worker.terminate();
      signal.removeEventListener('abort',abort);
      if (error) reject(error);
      else resolve(sha256);
    }
    function abort() { finish(Error('已中止')); }
    signal.addEventListener('abort',abort);
    worker.onerror = () => finish(Error('无法启动校验程序，请刷新网页。'));
    worker.onmessage = ({data}) => {
      if (data.error) return finish(Error(data.error));
      status(job,'hashing',{hashed:data.offset});
      if (data.sha256) finish(null, data.sha256);
    };
    worker.postMessage(job.file);
  });
}
const url = job => '/uploads/' + pathId(job.id);
const done = job => job.offset === job.size;
function validOffset(n, size) {
  if (!Number.isSafeInteger(n) || n < 0 || n > size) throw Error('服务器返回的续传位置错误，请刷新后重试。');
  return n;
}
function beforeRetry(attempt, signal) {
  return new Promise((resolve, reject) => {
    function cancel() {
      clearTimeout(timer);
      reject(Error('已中止'));
    }
    const timer = setTimeout(() => {
      signal.removeEventListener('abort',cancel);
      resolve();
    }, 1000 * 2 ** attempt);
    signal.addEventListener('abort',cancel);
  });
}

async function send(job, signal) {
  let failures = 0;
  for (;;) {
    try {
      signal.throwIfAborted();
      status(job,'active', {message:'',speed:0});
      const confirmed = await request(url(job),'HEAD',null,{signal});
      signal.throwIfAborted();
      job.offset = validOffset(confirmed,job.size);
      let last = performance.now();
      while (!done(job)) {
        const end = Math.min(job.offset + chunkSize, job.size);
        const data = await request(url(job), 'PATCH',
          job.file.slice(job.offset, end, 'application/offset+octet-stream'), {
            headers:{'Upload-Offset':String(job.offset)}, signal, timeout:180000,
          });
        signal.throwIfAborted();
        const offset = validOffset(data.offset,job.size);
        if (offset !== end) throw Error('服务器写入位置不符，请重新选择原文件。');
        const now = performance.now();
        const speed = (offset - job.offset) / Math.max(1,now - last) * 1000;
        status(job,'active', {
          offset, speed:job.speed ? job.speed * 0.7 + speed * 0.3 : speed,
          expiresAt:data.expiresAt,
        });
        last = now;
        failures = 0;
      }
      // 尾块确认与服务器独立校验可能间隔数分钟，期间不允许继续追加或取消。
      status(job,'checking',{speed:0});
      const game = await request(url(job)+'/complete','POST',null,{signal,timeout:15*60000});
      signal.throwIfAborted();
      runtime.delete(job.id);
      status(job,'done',{gameId:game.id});
      window.dispatchEvent(new CustomEvent('upload-complete',{detail:game}));
      return;
    } catch (error) {
      if (signal.aborted || ![0,409,502,503,504].includes(error.status) || failures >= 3) throw error;
      status(job,'reconnecting',{message:`正在核对服务器进度（第 ${failures+1} 次）`, speed:0});
      await beforeRetry(failures++,signal);
    }
  }
}

async function run(job) {
  const controller = new AbortController();
  const {signal} = controller;
  job.controller = controller;
  try {
    job.message = '';
    if (!job.digest) {
      status(job,'hashing',{hashed:0});
      const digest = await hash(job,signal);
      signal.throwIfAborted();
      if (job.sha256 && digest !== job.sha256.toLowerCase()) {
        job.file = null;
        throw Error('内容与原文件不同，已停止续传。请重新选择原件。');
      }
      job.digest = digest;
    }
    if (job.temporary) {
      status(job,'creating');
      const task = await request('/uploads','POST',{
        name:job.name, size:job.size, sha256:job.digest,
      },{signal});
      signal.throwIfAborted();
      if (!task.id || task.sha256 !== job.digest || task.size !== job.size) throw Error('服务器文件标识与所选文件不一致。');
      if (runtime.has(task.id)) throw Error('此文件已在传输列表中，请继续原任务。');
      runtime.delete(job.id);
      Object.assign(job,task,{temporary:false});
      runtime.set(job.id,job);
    }
    if (job.resetRequired) {
      status(job,'creating');
      await request(url(job)+'/retry','POST',null,{signal});
      job.resetRequired = false;
    }
    await send(job,signal);
  } catch (error) {
    if (signal.aborted || runtime.get(job.id) !== job) return;
    if (error.status === 422) {
      job.resetRequired = true;
      job.file = null;
      job.digest = null;
    }
    status(job,'failed',{message:error.message,speed:0});
    window.dispatchEvent(new Event('upload-error'));
  }
}

export function start(file, task, settings) {
  checkFile(file,task);
  const free = settings.freeBytes - settings.reserveBytes - (settings.reservedBytes || 0);
  if (!task && file.size > free)
    throw Error(`空间不足，仍缺 ${bytes(file.size - free)}。预留存档空间已扣除。`);
  if (task && !/^[a-f\d]{64}$/i.test(task.sha256)) throw Error('原始摘要缺失，无法续传。');
  const job = {
    id:'local-'+key(), kind:'upload', name:file.name, size:file.size, offset:0,
    ...task, remote:false, temporary:!task, file,
    // 选错原件在浏览器内即被拒绝。仅服务器整包校验失败需要重置临时文件。
    resetRequired:task?.remote ? task.status === 'failed' : !!task?.resetRequired,
  };
  runtime.get(job.id)?.controller.abort();
  runtime.set(job.id,job);
  run(job);
}
export function pause(id) {
  const job = runtime.get(id);
  if (!job || !['hashing','active','reconnecting'].includes(job.status)) return;
  job.controller.abort();
  status(job,'paused',{speed:0,message:''});
}
export function resume(id) {
  const job = runtime.get(id);
  if (!job?.file || !['paused','failed'].includes(job.status)) return;
  run(job);
}
export async function cancel(task) {
  const job = runtime.get(task.id);
  if (job && ['creating','checking'].includes(job.status)) throw Error('服务器正在处理，请稍后刷新。');
  pause(task.id);
  if (!task.temporary) await request(url(task),'DELETE');
  runtime.delete(task.id);
}
export function clear() {
  for (const job of runtime.values()) job.controller.abort();
  runtime.clear();
}
export function merge(records) {
  const tasks = new Map(runtime);
  for (const record of records) {
    const job = tasks.get(record.id);
    if (record.kind !== 'upload') {
      tasks.set('device:'+record.deviceId+':'+record.id,{...record,remote:true});
      continue;
    }
    if (!job) {
      tasks.set(record.id,{...record,remote:true});
      continue;
    }
    if (['done','canceled'].includes(record.status) && ['paused','failed'].includes(job.status)) {
      runtime.delete(record.id);
      tasks.set(record.id,{...record,remote:true});
    }
    if (record.status === 'failed' && job.status === 'failed') job.resetRequired = true;
  }
  return [...tasks.values()];
}

