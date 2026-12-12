export const base = '/api/v1';
export const pathId = id => encodeURIComponent(id);
export const key = () => Array.from(crypto.getRandomValues(new Uint8Array(16)),
  b => b.toString(16).padStart(2,'0')).join('');

export class ApiError extends Error {
  constructor(message, status, retryable = false) {
    super(message);
    this.status = status;
    this.retryable = retryable;
  }
}
export async function request(path, method='GET', body, opt={}) {
  const headers = new Headers(opt.headers);
  if (body != null && !(body instanceof Blob) && !(body instanceof FormData)) {
    headers.set('Content-Type','application/json');
    body = JSON.stringify(body);
  }
  const ctl = new AbortController();
  const cancel = () => ctl.abort();
  if (opt.signal?.aborted) cancel();
  opt.signal?.addEventListener('abort',cancel);
  const timeout = setTimeout(cancel, opt.timeout || 25000);
  try {
    const response = await fetch(base + path, {
      credentials:'same-origin', referrerPolicy:'same-origin', mode:'same-origin', cache:'no-store', redirect:'error',
      method, headers, body, signal:ctl.signal,
    });
    const text = method === 'HEAD' ? '' : await response.text();
    let data;
    try {
      if (text) data = JSON.parse(text);
    } catch {
      if (response.ok) throw new ApiError('服务返回了无法识别的数据，请刷新页面。', response.status);
    }
    if (!response.ok) {
      if (response.status === 401 && !opt.allow401) window.dispatchEvent(new Event('session-expired'));
      const message = data?.message || ({
        401:'请重新登录。', 403:'无权执行此操作。', 404:'记录不存在或已经过期，请刷新列表。',
        409:'进度有变化，请重新载入。', 410:'上传任务已过期，请从游戏库重新上传。',
        413:'文件太大。', 429:'操作过于频繁，请稍后重试。',
        507:'服务器可用空间不足。',
      }[response.status] || `请求失败（${response.status}）`);
      throw new ApiError(message, response.status, data?.retryable || response.status >= 500);
    }
    if (method === 'HEAD') {
      const offset = response.headers.get('Upload-Offset');
      if (offset == null || !/^\d+$/.test(offset)) throw new ApiError('服务器未返回有效上传进度。', 0);
      return Number(offset);
    }
    return data;
  } catch (error) {
    if (error instanceof ApiError || opt.signal?.aborted) throw error;
    throw new ApiError('连接中断或服务器未响应，请检查网络后重试。', 0, true);
  } finally {
    clearTimeout(timeout);
    opt.signal?.removeEventListener('abort', cancel);
  }
}

