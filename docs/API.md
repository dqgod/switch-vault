# Switch Vault API v1

**适用版本**　服务端 `0.2.1-dev`，协议号仍为 `1`。0.1 系列的原包下载路径继续保留。0.2 增加仅配对设备可读的安装索引和逐项内容接口。旧服务能响应探活不代表支持这两项接口。索引不可用时停止安装，不能把原包作为替代安装输入。

[实现约定](实现约定.md) · [安装兼容性](安装兼容性.md) · [部署与维护](部署与维护.md) · [测试报告](测试报告.md)

## 通用约定

- 统一前缀 `https://<主机>:<端口>/api/v1`。下文省略前缀。默认请求与响应均为 UTF-8 JSON，成功直接返回对象或数组。表格列出字段名，单独注明的文件、表单与 HEAD 请求除外。
- 时间为 UTC RFC 3339。服务器生成的对象 ID 为 32 位小写十六进制字符串。Title ID 为 16 位大写十六进制字符串，保留前导零。SHA-256 为 64 位小写十六进制字符串。长度和偏移单位为字节，速度为字节每秒。
- 管理员使用会话 Cookie。登录和管理端写请求的 `Origin` 必须与 `https://` 加请求的 `Host` 一致。设备发送 `Authorization: Bearer <token>`。存在此头时以设备凭据鉴权，不回退到管理员会话。每个受保护的请求重新检查身份。设备配对接口使用一次性码。
- 客户端先核对实际 TLS 证书的完整 DER SHA-256 指纹，再发送配对码或令牌。更换证书须核对新指纹并重新配对。`/health` 的响应只用于比对。认证服务端、获取服务器文件、确认游戏使用权是三个独立步骤。
- 业务错误返回 `{code,message,requestId,retryable}`，响应头 `X-Request-ID` 对应同一请求。`retryable` 当前仅在 429 或 5xx 为真。HEAD 没有正文。静态文件及标准 HTTP 范围响应可能没有 JSON 错误体。读取方必须独立检查响应码、对象标识、区间、长度与摘要。
- 未登录、会话过期或设备已撤销通常为 401，身份或档案权限不符为 403，记录或文件不存在为 404，状态冲突或已入库原件不可用为 409，尚未清理的过期上传续传、重试或完成请求为 410，包校验失败为 422，限速为 429，上传空间不足为 507。NCA 范围请求还使用 412 和 416。

## 登录、设置与审计

| 请求 | 身份 | 数据与行为 |
| --- | --- | --- |
| `GET /health` | 公开 | `{protocol:1,version,fingerprint}` |
| `POST /sessions` | 公开 | `{password}`。成功设置 `__Host-switchvault`，有效期 12 小时，`Secure`、`HttpOnly`、`SameSite=Strict`，路径为 `/` |
| `DELETE /sessions/current` | 管理员 | 注销本次会话，并清除 Cookie |
| `POST /password` | 管理员 | `{password,newPassword}`。新密码至少 12 个字符、最多 512 个 UTF-8 字节。更改后注销全部网页会话并使未消费的配对码失效，已配对设备的令牌保留 |
| `GET /settings` | 管理员 | `{name,reserveBytes,reservedBytes,totalBytes,freeBytes,gameBytes,saveBytes,uploadBytes,dataDir,fingerprint,version,os,backupDays,lastBackupAt}` |
| `PATCH /settings` | 管理员 | 同时提交 `{name,reserveBytes,backupDays}`，返回新设置。名称最多 60 个字符，存档预留 0 至 1 TiB，备份提醒间隔 1 至 365 天 |
| `GET /logs` | 管理员 | 无参数时返回最近 300 条数组。有参数时支持 `q`（按字面匹配操作、请求号、身份和状态码）、`limit`（1–100，默认 50）、`before`（上页的 `next` 字符串），返回 `{items,next}`，末页 `next` 为空字符串。按写入倒序，单条 `{createdAt,actor,action,status,requestId}` |

同一 IP 在一分钟内累计 6 次密码失败后，新尝试会被限速。验证成功会清除该 IP 的失败计数。`reserveBytes` 是为存档保留的空间，`reservedBytes` 是未完成上传还需写入的总量。`uploadBytes` 统计已确认的临时内容。`lastBackupAt` 取自部署工具写入的 `last-backup.txt`，未取得有效时间时返回空字符串。备份提醒不会触发停服或备份。

[路由与审计](../server/main.go)记录写请求、显式上传 HEAD、错误以及读取 `/archive`、`/content`、`/install-index`、`/nca/{contentId}` 的操作。`actor` 为访客、管理员或设备 ID。`action` 记录方法、路由、可用的对象 ID 和操作阶段。设备任务上报还记录任务类别与状态。`status` 是 HTTP 响应码，已发出 206 后发生断流仍可能记录 206。审计行无法证明文件收齐或安装成功。排查时凭请求号和任务号关联客户端结果，勿把密码、配对码、令牌、原始用户 ID 或文件内容写入日志。

## 配对、设备与玩家

| 请求 | 身份 | 数据与行为 |
| --- | --- | --- |
| `POST /pairing-codes` | 管理员 | `{code,expiresAt}`。6 位数字字符串，保留前导零。一次仅一个有效码，5 分钟有效。重新生成、成功消费、连续错 5 次或重启服务后旧码失效 |
| `POST /devices/pair` | 配对码 | 提交 `{code,name}`，返回 `{id,name,token}`。令牌仅本次响应发放，服务端保存摘要。错误码包括 `code_wrong`（错误）、`code_locked`（已错五次）、`code_expired`（过期）、`code_used`（已用）、`code_replaced`（已换新）、`code_inactive`（无有效配对码）。旧码诊断仅在当前进程中短暂保留摘要，最多 32 份，不能用于登录 |
| `GET /devices` | 管理员 | `[{id,name,revoked,lastSeen}]`，最近访问时间约每 30 秒更新一次 |
| `PATCH /devices/{id}`、`DELETE /devices/{id}` | 管理员 | 改名提交 `{name}`。撤销只使凭据失效，保留历史 |
| `GET /profiles` | 两端 | `[{id,name,deviceIds}]`。管理员可见全部和授权列表，设备只能看获授权的档案，设备侧 `deviceIds` 为空数组 |
| `POST /profiles` | 两端 | `{name}` 返回 `{id,name}`。设备创建时同时为该设备授权 |
| `PATCH /profiles/{id}` | 管理员 | `{name}` 修改档案名称。玩家与设备名称均最多 60 个字符 |
| `PUT /profiles/{id}/devices/{deviceId}`、`DELETE /profiles/{id}/devices/{deviceId}` | 管理员 | 授予或撤销指定档案权限。撤销时同时解除对应绑定 |
| `GET /bindings`、`PUT /bindings` | 设备 | 查询本机 `[{userId,profileId}]` 或提交 `{userId,profileId}`。`userId` 是本机用户稳定摘要。只可绑定有权访问的档案。同设备内一个档案仅绑定一个用户，一个用户同时对应一个档案 |

档案访问权控制存档的读取，精确绑定控制设备写入备份。不同设备可分别取得同一档案的权限。游戏分发使用配对设备身份和上架状态，玩家绑定不授予游戏使用权。

## 存档导入与历史版本

存档上传一次一份，使用 `multipart/form-data` 的 `file` 字段，ZIP 最大 512 MiB。解压后总量上限 1 GiB，最多 10,000 个存档节点。目录及清单校验见 [ZIP v1](实现约定.md#4-存档-zip-v1)。[测试样本](fixtures/save-v1-test.zip)仅限隔离环境，禁止导入真机。

| 请求 | 身份 | 数据与行为 |
| --- | --- | --- |
| `POST /save-previews` | 管理员 | 接受 ZIP v1 或外部单份存档 ZIP。返回 `{id,external,titleId,gameVersion,note,files,emptyDirs,size}`，`files` 每项为 `{path,size,sha256}`。预览 1 小时有效 |
| `POST /save-previews/{id}/commit` | 管理员 | `{profileId,titleId,title,note}`，带 `Idempotency-Key`。外部包手动指定 Title ID 与玩家，归一化为 v1。成功返回新版本 |
| `POST /saves` | 设备 | 表单含 `file,profileId,titleId,title,userId,note`，带 `Idempotency-Key`。仅接受带清单的 v1。`protected=true` 用于导入前自动备份。服务端按凭据确定设备，核对绑定，返回新版本 |
| `GET /saves` | 两端 | 可选查询项 `profileId`、`titleId`、`saveType=account`。按记录创建顺序倒序返回版本数组。管理员含回收站和不可用项，设备只见授权档案中未删除、可用的版本 |
| `GET /saves/{id}/archive` | 两端 | 下载未删除的可用 ZIP。读取前复算摘要，异常时隔离并返回 409。ETag 为带双引号的 `archiveSha256` |
| `PATCH /saves/{id}` | 管理员 | `{note}`、`{favorite}` 或同时提交，返回版本。备注最多 512 字，编辑展示信息不会改写 ZIP |
| `DELETE /saves/{id}`、`POST /saves/{id}/recover` | 管理员 | 移入回收站或恢复，保留原编号。收藏和受保护版本不可移除。删除满 30 天后由清理任务处理 |
| `POST /saves/{id}/release` | 设备 | `{userId,replacementId}`。成功导入后解除上一恢复点的保护。替换点必须为该设备、该用户、同档案、同游戏下更新且仍受保护的可用版本 |

版本对象含 `id, saveId, profileId, titleId, title, saveType, version, gameVersion, note, deviceId, source, external, favorite, deleted, protected, size, archiveSha256, createdAt, available`。`id` 与 `saveId` 相同。网页上传的 `deviceId` 为空。`version` 是档案、Title ID 与存档类型组内的单调序号，`gameVersion` 可以未知。

两条创建版本的路由均要求 16 至 100 位字母、数字、下划线或连字符组成的 `Idempotency-Key`。每次主动创建换新键，网络重试沿用原键和原始内容。以调用身份和请求键定位已有操作，网页请求的载荷摘要包含原预览 ID，设备请求包含原 ZIP 摘要。同键同请求复用原结果，同键异请求返回 409。

## 游戏上传、上架与原包下载

| 请求 | 身份 | 数据与行为 |
| --- | --- | --- |
| `POST /uploads` | 管理员 | `{name,size,sha256}`，非空、最大 1 TiB。支持 NSP、NSZ，BIN 仅供传输测试。返回任务。同摘要同大小的非失败、非取消任务可以复用 |
| `GET /uploads/{id}`、`HEAD /uploads/{id}` | 管理员 | GET 取任务，HEAD 返回 `Upload-Offset` 和 `Upload-Length`。取消的任务不能续传 |
| `PATCH /uploads/{id}` | 管理员 | 头部 `Upload-Offset` 和 `Content-Length`，请求体为连续原始字节，单次 1 字节至 16 MiB。落盘后更新确认位置，返回任务及 `Upload-Offset`。错位返回 409，重新 HEAD 取进度 |
| `POST /uploads/{id}/complete` | 管理员 | 复算整包摘要、检查结构及清单。摘要不符返回 422，格式未通过则仅保留待核验条目。成功返回游戏对象。重复完成复用原条目 |
| `POST /uploads/{id}/retry` | 管理员 | 仅失败任务可重置。不存在已登记或待核实的正式文件时，清空该任务临时文件，从 0 开始 |
| `DELETE /uploads/{id}` | 管理员 | 取消并移除未完成的临时数据。已完成或校验中的任务拒绝取消 |
| `GET /games` | 两端 | 管理员可见全部。设备仅可见 `published && verified && available` 的条目 |
| `PATCH /games/{id}` | 管理员 | 可分别修改 `title,titleId,version,published`，返回游戏对象。已核验的 Title ID 不可改成其他值。上架检查内容可用性及同一游戏内容版本的冲突 |
| `PUT /games/{id}/cover`、`GET /games/{id}/cover` | 管理员写，两端读 | 上传 PNG 或 JPEG 的原始字节，上限 4 MiB，宽高不超过 4096。网页会等比缩小到最长边 1280 以便主机解码。设备只读取已上架可用条目的封面 |
| `GET /games/{id}/content` | 两端 | 返回完整原始包或标准 HTTP Range，ETag 为带双引号的**原包** SHA-256。管理员可取可用条目，设备还须通过上架与校验检查 |

游戏对象含 `id,title,titleId,version,contentVersion,size,sha256,format,published,verified,available,reason,cover,createdAt`。`version` 为展示文本，`contentVersion` 为系统内容版本数字，0 是有效版本。`cover` 为站内路径或空字符串。`verified` 只反映包结构与清单摘要检查。上架不会在任何主机上写内容库。

未完成上传从创建、最近一次有效写入或重置起保留 7 天。浏览器采用 8 MiB 分块，重新选择原件时先独立验证长度和全量 SHA-256。服务重启后重新查询确认偏移，收齐后显式请求完成。协议借鉴 tus 的偏移语义，未宣称完整兼容。

## 0.2 新增的主机安装数据

[分发实现](../server/distribution.go) · [包检查](../server/package.go) · [客户端解析](../client/source/content_plan.cpp)

**仅设备凭据可访问。** 网页管理员直接请求下列接口会收到 403。它们只返回数据，服务器没有让 Switch 远程执行安装或恢复的控制指令。

### GET /games/{id}/install-index

返回该设备当前可下载的安装计划。首次请求、缓存淘汰或原包身份变化时重新核对原件 SHA-256、包内清单、Title ID 和内容版本。索引进程内缓存至多 8 项，冷启动可能需要等待扫描。响应按 Meta 在前排序。

| 字段 | 语义 |
| --- | --- |
| `gameId, titleId, contentVersion` | 游戏条目 ID、应用本体 ID、数字内容版本，必须与选中的游戏一致 |
| `sha256, size` | 上传原包的摘要和长度 |
| `installedSize` | 各项还原成原始 NCA 后的字节数总和。未包含客户端分段缓存、额外空间余量和文件系统开销 |
| `chunkSize` | 4,194,304 字节。客户端拒绝不支持的块大小 |
| `requiresRightsCheck` | 布尔值。包目录含 `.tik` 文件时为真，扩展名不区分大小写。客户端对缺失字段按真处理。真表示阻止本版实验安装，假只表示未发现这类文件，不能作为使用许可 |
| `contents[]` | 每项仅含 `contentId,type,size,sha256`。ID 为本项 SHA-256 的前 32 位小写十六进制字符，长度与摘要对应本项原始 NCA 字节流。受支持的类型有 Meta、Program、Control、Data、Manual、HtmlDocument、LegalInformation |

### GET /games/{id}/nca/{contentId}

| 请求 | 结果 |
| --- | --- |
| 无 `Range` | 200，完整单项内容。HEAD 只取响应头 |
| `Range: bytes=<起点>-<终点>` 且 `If-Range: "<本项摘要>"` | 206，单个闭区间，长度最多 4 MiB，可跨内部校验块。返回 `Content-Range`、`Content-Length`、`ETag`、`Accept-Ranges: bytes` |
| 带范围但 `If-Range` 缺少或不匹配 | 412，重新获取安装索引并比较完整计划，禁止拼接不同对象 |
| 区间倒置、越界、缺端点、多段或过长 | 416，`Content-Range: bytes */<本项总长度>` |
| 无此内容 ID、原件或内容发生变化、授权已撤销或已下架 | 根据失败阶段返回 404、409、401 或 403。已发响应时也可能提前结束 |

此处 ETag 是带引号的**单项** SHA-256。客户端只追加严格匹配的 206，检查范围起止、总长度、ETag 和实际收到的字节数。服务器每个校验块重新检查摘要与分发权限。连续压缩 NCZ 按需还原为原始 NCA，反向定位或解码器过期可能从头重建。索引与逐项接口不返回票据、证书、NCZ 段表或私有段参数。`/content` 保留上传原件，原件内可能含这些附带文件，请保护服务数据、账号和备份。

## 任务与结果含义

- `GET /tasks` 返回任务数组。管理员看上传和所有设备任务，设备只看自己的上报。超过约 30 秒未更新的活跃网页上传在查询时显示为暂停。上传任务含 `id,kind,name,size,offset,sha256,status,expiresAt,updatedAt,message,gameId,deviceId,speed`。设备下载在 active 或 checking 状态超过 30 秒无更新时附加 `stale:true`，仍保留真实的 `status`。设备上报的任务没有 `sha256`、`expiresAt`。
- `PUT /device-tasks/{id}` 仅设备可用。提交 `{kind,name,size,offset,status,message,gameId,speed}`，无进度可用时可将数值置 0。任务 ID 采用与操作键相同的字符及长度范围。按 `(deviceId,id)` 定位，类别、总长度及游戏条目 ID 必须与原记录一致。下载上报可带正整数参数 `?seq=`，服务器只接受更大的序号，尚未使用序号的旧客户端保持兼容。已完成或已取消的任务拒绝旧状态覆盖。安装或导入的迟到检查不会覆盖失败和待核实状态。返回 `applied` 表示本次是否更新，审计记录中标记忽略及保留状态。接口返回当前记录，调用方应读取结果。
- `kind` 取 `upload`、`download`、`install`、`restore`、`backup`，其中 `upload` 由服务端管理。`status` 取 `paused`、`active`、`checking`、`done`、`failed`、`canceled`、`pending`。
- 下载原包、暂存 NCA 都上报 `download`，两者各自的 `done` 只表示对应数据已校验。安装使用另一个任务号，`install` 同时用于已安装内容的主动系统复查。其 `done` 表示客户端报告系统核验通过，不能推断本次发生了新安装或玩家已启动。`pending` 需回到原主机核对。详细判据见[安装兼容性](安装兼容性.md)。
