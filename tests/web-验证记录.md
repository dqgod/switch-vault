# Web 管理端验证记录

2026-12-12，在 Windows 本机启动独立的 Switch Vault 0.1.0-dev HTTPS 服务。Chrome 159.0.8154.59 与 Edge 146.0.3856.84 均运行 [web-e2e.cjs](web-e2e.cjs) 完成下列检查，退出码均为 0。测试使用 Node.js 22.15.1、Playwright Core 1.66.0 与 Go 1.26.12。测试服务程序 SHA-256 为 `e9e3211a3d870ab2f368af386ec00cc96890c3e546b9df9babcf4db7822f366b`，该值仅标识本轮 Windows 测试构建。

## 0.2.5 追加检查

Chrome 159 使用独立 HTTPS 服务。在设备端模拟超过 30 秒没有上报的下载，状态显示为待更新。追加 305 次上传 HEAD 请求后，网页仍可通过任务号定位更早的记录。翻页、返回第一页、百分号与下划线按字面检索、390 像素窄屏均通过。设备身份、任务与地址均为本地测试数据。参见[桌面日志](web-evidence/web-audit.png)及[窄屏检索](web-evidence/web-audit-mobile.png)。

## 验证范围

使用本地回环地址、随机端口、随机测试密码及全新临时数据目录。两次终止服务进程并重新启动，沿用同一个数据库。只有本轮测试进程的浏览器上下文允许隔离服务的自签名证书。未修改系统证书、浏览器常用配置、真实存档或主机数据。

| 相关编号 | 本次可观察结果 | 结论 |
| --- | --- | --- |
| M0-02 | 通过登录页创建玩家，预览并上传两次合成 ZIP，得到 v1 和 v2。终止服务后重启，浏览器下载 v1，与原始 ZIP 的每个字节一致，保留中文路径、空目录和空文件 | 通过 |
| C1、C2 | 错误密码被拒，正确密码进入管理端。网页生成 6 位码，通过 API 以模拟设备配对，网页授予和取消玩家权限、改设备名、撤销设备。改密码和退出后访问管理接口得到 401 | 本轮浏览器及模拟凭据检查通过，真机配对与多机验证另计 |
| S1、S2 | 将下载的 v1 重新上传后得到 v3。外部 ZIP 手动填 Title ID 和档案后入库。带上级路径的 ZIP 被拒。备注包含 HTML 时按文字显示。收藏阻止移除，取消收藏后可移入回收站并恢复。搜索 Title ID 和查看版本历史正确 | 本轮网页流程通过，需另验主机读档 |
| G1-02 | 在第一个 8 MiB 分段确认后，通过浏览器离线模式中断第二个请求，显示重连提示。暂停后恢复网络，强制终止服务、重启并刷新页面。同名同大小但内容有差异的文件被拒，已确认位置未变。选回原文件后从 8 MiB 继续 | 通过 |
| G1-03 | 对已写入的分段丢弃响应，浏览器自动核对偏移，服务器只收到一次有效提交。另在传输中修改一个字节，服务端拒绝完成，原任务选回正确文件可以重试。合成 NSP 和 NSZ 测试包在网页完成摘要校验、上架和下架。普通 BIN 无上架操作 | 网页和隔离服务部分通过，真实安装另验 |
| G1-04 | 模拟浏览器拖放，确认取消未完成任务后状态为 canceled | 网页取消通过，到期释放由服务测试覆盖 |
| OPS-01 | 在本轮测试盘上将存档预留改为 1 TiB 后，网页展示空间缺口并阻止新上传，游戏条目数量不变 | 网页拦截通过，服务器存档预留另验 |
| 其他 | PNG 封面从 2560×1440 等比缩小为 1280×720，更新游戏名和版本，搜索日志入口可用。无备份记录时提示，模拟最新备份标记后提示消失。390×844 无页面级横向溢出 | 通过。标记测试只验证提示逻辑 |

本轮使用的 ZIP 是 [save-v1-test.zip](../docs/fixtures/save-v1-test.zip)。两个测试游戏容器仅含程序生成的填充字节与对应清单，NSZ 样本含连续 Zstandard 压缩段，均不可用于安装。大文件 32 GiB、Linux 部署、系统信任链和 Switch 真机结果须另行记录。

| 校验对象 | SHA-256 或偏移 |
| --- | --- |
| 合成 ZIP 原件与下载件 | `fe30ad5d27cd6de0a719de7e1c8489dcbdfb340bd07a93c0fb200bd03591a1d0` |
| 17 MiB + 13 字节正确样本 | `19baf2c62b939723555a316fdaf5ac93e984f9fe047802ff5e2e50fcbe3b3b88` |
| 有效上传分段的起始位置，单位为字节 | `0`、`8388608`、`16777216` |
| 本轮合成 NSZ 样本 | `257e4d26a5ecebfae5ea381a5bd50b26f4a84eb9fe95f2c1fac4698a1b5a0809` |

## 界面检查

[空状态](web-evidence/web-empty.png) · [电脑概览](web-evidence/web-overview.png) · [存档库](web-evidence/web-saves.png) · [传输暂停](web-evidence/web-paused.png) · [窄屏概览](web-evidence/web-mobile.png)

截图来自运行服务的 Chrome，使用合成数据。屏幕尺寸检查覆盖 1440×900 与 390×844，窄屏属于桌面浏览器窗口测试。已修正容量数字换行，保留表格在窄屏上的独立横向滚动。

## 复现

在项目根目录运行下列 PowerShell 命令，需装有相应浏览器、Go 及支持 `node:zlib` 中 `zstdCompressSync` 的 Node.js。测试在临时目录自行创建数据，退出后清理该目录。用例不会连接正在使用的服务器。第二个参数可省略，提供时保存截图。

```powershell
New-Item -ItemType Directory -Force dist/web-test
go build -o dist/web-test/vault.exe ./server
npm.cmd install --prefix dist/web-test --ignore-scripts --no-audit --no-fund --save-exact playwright-core@1.66.0
$env:NODE_PATH = (Resolve-Path dist/web-test/node_modules).Path
$env:SV_BROWSER = "chrome"
node tests/web-e2e.cjs dist/web-test/vault.exe dist/web-test/shots
$env:SV_BROWSER = "msedge"
node tests/web-e2e.cjs dist/web-test/vault.exe
```

## 实现与依赖

- 正式界面使用原生 ES 模块和浏览器 API。Go 的 `embed` 将网页打进单个服务文件。更新网页后应重新构建服务。运行环境无需 Node、CDN 或互联网。
- 文件 SHA-256 通过 Worker 每次最多读取 4 MiB，HTTP 上传每段上限为 8 MiB。刷新后按服务器已确认的字节数恢复。恢复前重新读取本地原件并核对整个 SHA-256。页面关闭时停止本地读取，原件及登录密码不写入浏览器本地存储。
- 遇到临时网络中断，上传会按 1、2、4 秒的间隔重查进度。服务器已落盘但响应丢失时，由 HEAD 返回的已确认位置决定下一次发送的起点。重试耗尽会保留任务入口。
- 增量摘要来自 `@noble/hashes@1.8.0`，按 [MIT 许可](../web/noble-hashes-LICENSE.txt) 随项目分发，许可全文也位于 [sha256.js](../web/sha256.js) 顶部。构建时用 `esbuild@0.25.10` 打包浏览器入口 `export { sha256 } from '@noble/hashes/sha2.js';`，参数为 `--bundle --platform=browser --format=iife --global-name=Noble --legal-comments=inline`。一般构建直接使用已提交的静态文件。
