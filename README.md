# Switch Vault

在家庭局域网内管理 Switch 游戏进度和自有游戏包。Switch 原生客户端直接连接 Linux 服务，浏览器管理玩家、备份版本和传输任务。日常使用不依赖电脑、DBI 或 USB 连接。

**开发预览版**　客户端 0.2.6 · Linux 服务 0.2.1-dev · API v1

[下载预览版](https://github.com/dqgod/switch-vault/releases) · [使用手册](docs/使用手册.md) · [部署与迁移](docs/部署与维护.md) · [实测记录](docs/测试报告.md) · [安装限制](docs/安装兼容性.md)

| 原生客户端 · 存档管理 | 网页端 · 服务概览 |
| --- | --- |
| [![客户端存档页](client/tests/views/shelf-3.png)](client/README.md) | [![管理网页](tests/web-evidence/web-overview.png)](docs/使用手册.md) |

以上界面使用合成测试数据。可查看[焦点移动与滚动过程](client/tests/views/README.md)。原始[交互原型](docs/ui/README.md)独立保留，不连接真实服务。

## 可以做什么

- **备份与核对**　按本机用户、玩家档案和游戏区分版本。支持带备注备份、收藏、回收站、浏览器取回 ZIP、外部 ZIP 归一化，以及主机端逐文件只读比对。
- **游戏包管理**　网页可拖入本人有权使用的单个 NSP 或受支持的 NSZ 本体，检查内容摘要、管理封面与上架状态。主机按 256 MiB 分段保存，支持暂停、重试、续传及 SHA-256 核验。
- **家庭服务**　HTTPS、首次配对指纹、设备撤权、SQLite 和文件存储、容器自启、升级前备份与空目录还原。数据目录、IP、端口和设备身份均在部署或配对时确定。

### 验证边界

一台 HOS 23.0.1、Atmosphère 1.12.1 的 emuMMC 主机已验证原生启动、中文、手柄、配对、备份、网页取回、主机只读比对、原包下载及安装前检查。真机已验证保留配对升级至 0.2.6。按 **＋** 可选 30 分钟或 2 小时临时防休眠，退出后结束。存档页选游戏时，高亮框跟随方向键移动，到边缘才滚动整排封面，背景随选择渐变。其余验收目标见 [29 项验收清单](docs/首版验收清单.md)。

**真实存档覆盖与撤销、写入系统游戏库和实际启动尚未通过真机验收。** 恢复和回滚已经过隔离故障测试，请先使用只读比对并保留独立备份。安装路径为实验功能。带授权票据的样本只允许下载，代码不导入票据。不要使用合成夹具恢复真实进度。仓库不提供游戏、真实存档、密钥、固件或设备凭据。

## 开始使用

1. 下载并解压发行包，在有 Docker 的 Linux x86_64 主机部署服务。部署时不需要任何游戏文件。
2. 用浏览器打开安装工具显示的 HTTPS 地址，核实证书指纹，使用初始密码登录并改密。选择「设备与玩家 → 添加 Switch」生成一次性配对码。
3. 将发行包里的 `switch/switch-vault` 复制到普通 SD 卡同名目录。在 Homebrew Menu 启动程序，按 **L** 进入设置。首次使用输入局域网 IPv4 和端口，核实指纹后配对并绑定档案。
4. 关闭游戏后选中游戏，按 **X** 备份，按 **Y** 查看历史。在历史内选定版本再按 **Y** 只读比对。选中「返回」按 **A** 回到上一级，**＋** 打开菜单。

已有服务器无需重新安装。更换主机、改地址或更换证书前，请阅读[迁移说明](docs/部署与维护.md)。浏览器无需安装客户端，Windows 管理脚本为可选工具。

## 从源码构建

**只构建 Linux 服务**　使用 Go 模块指定的工具链，在项目根目录运行以下命令。Web 静态文件内嵌在二进制中。

```bash
bash scripts/build-linux.sh
```

**Windows x64 完整构建**　需要 PowerShell 7.2+、Python 3.14+、Go、Node.js 22.15+、MSVC 的桌面 C++ 工具以及 Chrome 或 Edge。详见 [SDK 锁定与构建](scripts/sdk.md)。初次运行需要下载依赖。

```powershell
pwsh -File scripts/build.ps1 -FullTest
python -B -X utf8 scripts/package.py
python -B -X utf8 tests/check-release.py
```

依赖缓存齐备后可为构建增加 `-Offline`。额外的大文件回归另行执行，避免日常测试占用数十 GiB 空间。见[测试报告](docs/测试报告.md)与 [Linux FAT32 隔离回归](client/tests/fat32/README.md)。

## 项目资料

[需求与验收目标](docs/产品需求文档.md) · [实现约定](docs/实现约定.md) · [API](docs/API.md) · [客户端](client/README.md) · [维护说明](docs/开发交接.md)

第三方组件与许可分别见[客户端声明](client/THIRD_PARTY_NOTICES.txt)和[服务端声明](server/THIRD_PARTY_NOTICES.txt)。这是独立的家庭自制软件项目，与 Nintendo 无隶属关系。
