'use strict';
importScripts('/sha256.js');

// 校验每一个字节。使用固定窗口，在可中断的专用 Worker 内运行。
// SHA-256 状态只存于当前线程，刷新后须重新验证用户选回的文件。
onmessage = async ({data: file}) => {
  try {
    const hash = Noble.sha256.create();
    const windowSize = 4 * 1024 * 1024;
    let offset = 0, last = -Infinity;
    while (offset < file.size) {
      const end = Math.min(file.size, offset + windowSize);
      const part = new Uint8Array(await file.slice(offset, end).arrayBuffer());
      if (part.length !== end - offset) throw Error('partial read');
      hash.update(part);
      offset = end;
      if (performance.now() - last > 120) {
        postMessage({offset});
        last = performance.now();
      }
    }
    const sha256 = Array.from(hash.digest(), b => b.toString(16).padStart(2,'0')).join('');
    postMessage({offset, sha256});
  } catch {
    postMessage({error:'读取原文件失败。请确认文件仍在原位置，然后重新选择。'});
  }
};
