# 在 Windows 构建 Switch 客户端

根目录执行 `python -X utf8 scripts/sdk.py`。该命令使用 Windows x64、Python 3.14 或更新版本及系统的 curl.exe。无需管理员权限，无需改动系统环境变量。不要把 SDK 目录放在网络共享或不受信任的可写目录。

第一次会在 `dist/sdk` 下载并校验约 120 MiB 的依赖包，展开后由 devkitA64 交叉编译。为避免 Windows 路径长度和链接脚本转义问题，建议项目和缓存使用较短、无空格的英文路径。后续可以断网构建。

| 目的 | 在项目根目录执行 |
| --- | --- |
| 仅准备工具链 | `python -X utf8 scripts/sdk.py --prepare-only` |
| 重编所有客户端源码 | `python -X utf8 scripts/sdk.py --offline` |
| 自定义本项目缓存位置 | `python -X utf8 scripts/sdk.py --cache dist/sdk-custom --jobs 2` |
| 从干净 SDK 开始 | `python -X utf8 scripts/sdk.py --cache dist/sdk-clean` |
| Windows 故障注入与分段边界测试 | `python -X utf8 client/tests/run.py` |

客户端输出在 `dist/switch/switch-vault/`，包含 `switch-vault.nro` 和 [第三方声明](../client/THIRD_PARTY_NOTICES.txt)。脚本每次在全新的临时目录编译源文件，成功链接 ELF 后生成 NACP 元数据及 NRO，检查段边界、图标和元数据，最后输出 SHA-256。编译失败会保留原有产物，记录结果时以本次程序退出码与打印的摘要为准。程序不会连接主机或将文件写入 SD 卡。

测试命令另需 Visual Studio 2022 的 C++ 桌面开发工具及 5 GiB 空闲空间。它以 Windows 文件系统适配器运行同一套归档、恢复、分段及安装结果判定代码。第一次按 SHA-256 获取 zlib 和 JSON 头文件，后续可用 `--offline`。测试只在全新隔离目录使用合成 ZIP。不能据此认定真机兼容。

## 原生网络协议联调

在已安装 Go 和 Visual Studio C++ 的 Windows 主机上执行以下两行。第二行会校验并编译 Mbed TLS 2.28.10、zlib 及原生 C++ 协议、恢复和归档模块，再用临时目录拉起 Go 服务，只监听 127.0.0.1 随机端口。配对码通过子进程的标准输入传递，不会访问正式服务器或 Switch。

```powershell
go build -o dist/protocol-go.exe ./server
python -B -X utf8 client/tests/protocol.py --server dist/protocol-go.exe
```

验证包括错误证书指纹、一次性配对、用户绑定、含中文路径的 MiniZip 往返、重试幂等、保护点删除拦截、隔离恢复及撤销、浏览器接口导入的外部包、两个 206 响应和下架后拒绝下载、设备撤权。游戏包使用不可执行的填充字节，仅验证传输和清单。测试结束后移除本次临时数据库、凭据和测试内容。下载包缓存在 `dist/test-sdk`，可传 `--offline` 复跑。

## 依赖与核验

- [版本锁定文件](sdk.lock.json)固定 devkitA64 GCC 16.1.0、binutils 2.46、newlib 4.6、libnx 4.12.0、switch-tools 1.13.1、FreeType、HarfBuzz、zlib/MiniZip、libjpeg-turbo、Mbed TLS 2.28.10 与 nlohmann/json 3.12.0 等组件。缓存应保留原始安装包，避免上游滚动仓库换版后旧文件失效。
- 首次制作锁文件时以 [devkitPro 官方仓库](https://devkitpro.org/wiki/devkitPro_pacman)的 `dkp-windows.db`、`dkp-libs.db` 对照包名和摘要，通过开发机的 gpgv 及 devkitpro-keyring 20241017-2 验证两份数据库与所选 devkitPro 包的签名。两枚签名公钥的指纹为 `BC26F752D25B92CE272E0F44F7FD5492264BB9D0`、`032F4C9D0B8FF3BC84019B7862C7609ADA219C60`。构建脚本按锁定的 SHA-256 校验初次下载，后续复用本机缓存。更新锁定版本时重新验证签名、依赖及许可。
- [官方应用模板](https://github.com/switchbrew/switch-examples/blob/master/templates/application/Makefile)和 [libnx](https://github.com/switchbrew/libnx/tree/v4.12.0) 定义目标架构与链接规则。当前使用 Mbed TLS 直接连接服务端，和客户端实现的服务器证书指纹验证配套。此版本仅用于家庭内网试验，后续发布前需复核 Mbed TLS 上游维护状况及当前补丁。
- [nlohmann/json](https://github.com/nlohmann/json/releases/tag/v3.12.0) 单头文件来自上游发布标签。[zlib](https://github.com/madler/zlib/releases/tag/v1.3.1) 源码仅用于 Windows 隔离测试。真实打包使用 devkitPro 提供的 Switch 静态库。
