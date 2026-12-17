# lis-workbench Windows 打包说明

## GitHub Actions 自动打包

每次 push 到 `main` 或 `feat/*` 分支，或手动执行 `workflow_dispatch`，GitHub Actions 会在 `windows-2022` runner 上构建 Win32 主程序并生成 NSIS 安装包。

当前 CI 产物面向 Windows 7 到 Windows 11 的兼容安装包：

| Job | Runner | Toolchain | LabelPrint | 产物 |
|-----|--------|-----------|------------|------|
| `windows-installer` | `windows-2022` | Visual Studio 2022 x64 | `labelprint-v1.2.10-windows-x64-vs2022-win7.zip` | 安装包、更新 zip、manifest |

CI 会从 LabelPrint GitHub Release 下载 `v1.2.10` 的 Win7 兼容包，通过 `build_main.ps1 -LabelPrintPackagePath` 传给 CMake，再用 `packaging/LISWorkbench.nsi` 打包。产物可从 Actions 页面下载 Artifacts。安装包会包含 `lis_workbench.exe` 和自动更新器 `Updater.exe`。安装包与更新 ZIP 均不分发 PDB 调试符号、本机配置或运行日志。出于隐私考虑，HIV 统计表 DOCX 模版不随安装包发布，需要在页面中通过 `上传模版` 放入安装目录 `templates\HIVStatisticsTemplate.docx`。常用电话 RTF 文件同样不随安装包发布，现场可在 `常用电话` 页面上传，或自行放入安装目录 `documents`。

推送与 `src/version.h` 一致的 `v*` 标签时，例如 `v2026.12.17`，CI 会自动创建或更新同名 GitHub Release 并上传产物。普通分支 push 和 PR 只生成 Actions artifact。

```text
LISWorkbench-Setup-<version>-win7-win11.exe
manifest.json
LISWorkbench-<version>-win7-win11.zip
```

自动更新产物由 `scripts/create_update_package.ps1` 生成：

```text
out/windows/update/updates/manifest.json
out/windows/update/updates/LISWorkbench-<version>-win7-win11.zip
```

Actions 会上传 `LISWorkbench-Updates-<version>-win7-win11` artifact。把其中的 `updates` 目录整体放到共享目录或 HTTP 目录后，系统设置页的更新源可分别指向该目录或其中的 `manifest.json`。设置页默认选择 LIS，已有有效共享目录／HTTP 选择保留，只显示当前来源对应的设置。LIS 来源复用现有数据库配置，每次新启动在登录前检查新版，自动下载、校验并安装重启，不受“自动检查更新”开关或每日次数限制；也可通过菜单手动检查。无新版或检查失败继续登录，关闭启动更新窗口可取消并退出。离线上传材料用 `make db-update-package` 获取正式 Release，上传端使用 Windows 10/11，操作说明在生成目录的 `README-upload.txt`。manifest 与 zip 同目录，便于同一份 manifest 兼容共享目录、普通 HTTP 和 GitHub Release。
更新 zip 不包含 HIV 统计表 DOCX 模版和常用电话 RTF 文件；自动更新不会覆盖现场已上传的 `templates\HIVStatisticsTemplate.docx` 或 `documents` 目录。

生成离线上传材料时，脚本优先用环境变量 `GH_TOKEN` 或 `GITHUB_TOKEN` 查询 Release，其次使用本机已登录的 `gh`，也支持匿名查询公开 Release。匿名请求遇到 GitHub API 限流时，可先运行 `gh auth login`，再重试 `make db-update-package`。

使用 GitHub Release 作为外网更新源时，系统设置页的 HTTP 地址填写：

```text
https://github.com/zemise/lis-workbench/releases/latest/download/manifest.json
```

系统设置页的 HTTP 地址为空时会默认填入这条 latest 地址，后续发布新版本不需要改客户端配置。

使用共享目录／HTTP 来源且启用系统设置页中的 `自动检查更新` 时，主程序启动后会延迟检查 manifest，每天最多一次；自动检查只提示新版本，用户确认后再下载并安装。也可以通过菜单栏 `系统 -> 检查更新` 手动触发同一套更新流程。

旧客户端首次须使用完整安装包升级主程序和 Updater；测试数据库更新时，数据库发布版本需高于已安装客户端，相同或较低版本不会触发安装。

如果现场更新失败，可在安装目录下的 `log\updater.log` 查看更新器日志并回传分析。

说明：GitHub Actions 不能真正提供 Windows 7 runner 做运行验证；这里的 “Win7-Win11” 表示使用 VS2022、静态 MSVC runtime、Win7 兼容宏和 LabelPrint Win7 兼容包构建出的安装包，目标是覆盖 Windows 7 到 Windows 11。

## 本地打包（macOS）

从项目根目录执行：

```bash
scripts/build_windows_package.sh
```

输出：

```text
out/windows/portable/LISWorkbench/result_search.exe
out/windows/installer/LISWorkbench-Setup.exe
```

## 实机开发（Windows）

前提：安装 CMake、Visual Studio 2022/2026。

```powershell
# 一键构建主程序（自动检测 VS 版本，默认优先 VS 2022）
.\scripts\build_main.ps1 -Run

# 全新构建
.\scripts\build_main.ps1 -Clean -Run

# 根目录快捷构建：构建主程序和 Updater，并输出 NSIS 安装包到 out\windows\installer
.\lis.ps1 build
```

## 实机打包（Windows）

推荐使用根目录快捷脚本：

```powershell
.\lis.ps1 rebuild-package -LabelPrintSource github -LabelPrintVersion v1.2.10
.\lis.ps1 rebuild-package -LabelPrintSource local -LabelPrintLocalPath "Z:\Local\Code\020 LabelPrint\LabelPrint"
.\lis.ps1 rebuild-package -LabelPrintSource package -LabelPrintPackagePath "C:\Deps\LabelPrint\labelprint-v1.2.10-windows-x64-vs2022-win7"
```

生成结果：

```text
out\windows\installer\LISWorkbench-Setup.exe
out\windows\update\updates\manifest.json
out\windows\update\updates\LISWorkbench-<version>-win7-win11.zip
```

`lis.ps1 build` 会从 `src\version.h` 自动读取版本号并生成 `out\windows\installer\LISWorkbench-Setup.exe`，但不会生成更新 zip/manifest，也不会在默认 `auto` 策略下下载远程 LabelPrint 包；默认会优先使用本地 LabelPrint 源码目录，并禁用外部 `find_package(LabelPrint)`，避免旧缓存或外部 package 造成 `/MD` 与 `/MT` 运行库不一致。`lis.ps1 package` 和 `lis.ps1 rebuild-package` 会从 `src\version.h` 自动读取版本号；需要覆盖时可传 `-AppVersion vYYYY.MM.DD` 或 `-AppVersion vYYYY.MM.DD.N`。
如果未显式传入 `-Generator`，`lis.ps1 package` 会优先复用现有 `build\main-app\CMakeCache.txt` 中的生成器；没有缓存时再按与 `build_main.ps1` 相同的规则解析实际 Visual Studio 生成器，并据此选择匹配的 LabelPrint release 包，避免 VS2026 构建误用 VS2022/Win7 包。

等价的底层命令如下：

```powershell
# Win32 主程序。默认优先使用 VS 2022，并静态链接 MSVC runtime，便于兼容 Windows 7。
# 正式打包建议通过 lis.ps1 从 GitHub release 下载 LabelPrint 包，或显式指定解压目录。
.\lis.ps1 rebuild-package -LabelPrintSource github -LabelPrintVersion v1.2.10

# NSIS 安装包
New-Item -ItemType Directory -Force out\windows\installer
& "C:\Program Files (x86)\NSIS\makensis.exe" /DAPP_VERSION=v2026.12.17 /DAPP_EXE=lis_workbench.exe /DBUILD_DIR=..\build\main-app\Release /DOUTPUT_DIR=..\out\windows\installer /DOUTPUT_NAME=LISWorkbench-Setup.exe packaging\LISWorkbench.nsi
```

如果只面向 Windows 10/11，可以使用 VS 2026 对应的 LabelPrint release 包：

```powershell
.\lis.ps1 rebuild-package -Generator "Visual Studio 18 2026" -LabelPrintSource github -LabelPrintVersion v1.2.10
```

`lis.ps1` 的 `-LabelPrintSource` 可选择 LabelPrint 来源：

- `github`：从 `zemise/LabelPrint` GitHub Release 下载并缓存 release 包，适合正式打包。
- `local`：使用 `-LabelPrintLocalPath` 指向本地源码，适合本机联调。
- `package`：使用 `-LabelPrintPackagePath` 指向已解压的 release 包。
- `auto`：默认策略，`package/rebuild-package` 使用 GitHub；`build/run` 优先使用本地 LabelPrint 源码目录。

`-LabelPrintPackagePath` 会传给 CMake 的 `CMAKE_PREFIX_PATH`，使主项目优先通过 `find_package(LabelPrint 1.2 CONFIG)` 使用 release 包。该路径必须是 release zip 解压后的根目录，且包含 `cmake\LabelPrintConfig.cmake`；路径无效时脚本会直接停止。

需要传入其他 CMake 变量时，可使用 `-CMakeArgs`：

```powershell
.\scripts\build_main.ps1 -Clean -Config Release -CMakeArgs "-DCMAKE_PREFIX_PATH=C:\Deps\LabelPrint\labelprint-v1.2.10-windows-x64-vs2022-win7","-DLIS_LABELPRINT_DIR=C:\src\LabelPrint"
```

`build_main.ps1` 会优先选择已安装的 VS 2022；如果本机没有 VS 2022，会自动退到已安装的 VS 2026。Windows 7 包必须安装 VS 2022 Build Tools 后再构建，也不要把 VS 2026 的 `Microsoft.VC*.CRT` 目录打进安装包。较新的运行库可能依赖 Win8+ 入口，例如 `CreateFile2`、`GetSystemTimePreciseAsFileTime`，在 Win7 上会启动失败。只面向 Windows 10/11 时可以显式使用：

```powershell
.\scripts\build_main.ps1 -Clean -Config Release -Generator "Visual Studio 18 2026"
```

安装脚本会在写入新程序前清理安装目录中旧包残留的 `MSVCP*.dll`、`VCRUNTIME*.dll`、`ucrtbase.dll` 和 `api-ms-win-crt-*.dll`。如果手动复制过运行库，建议先卸载旧版本或删除安装目录后再安装。

## Visual Studio 版本

| VS 版本 | CMake Generator |
|---------|----------------|
| VS 2022 (17.x) | `"Visual Studio 17 2022"` |
| VS 2026 (18.x) | `"Visual Studio 18 2026"` |

## 登录前配置

登录窗口采用左侧工作台标识、右侧账号表单的双栏布局；姓名作为账号预览信息，已有登录在独立区域选择。窗口保留原生输入控件，支持高对比度与 DPI 变化；来源模式在常规高度超过屏幕工作区时改用紧凑布局。小屏幕高 DPI 下收起左侧品牌栏，表单支持滚动，Tab 切换会将获得焦点的控件自动滚入可见区域。

同一 Windows 会话只允许一个工作台实例，重复启动会恢复已有窗口；不同目录的程序副本共用此限制。

启动主程序后必须先通过员工账号登录。登录窗口使用程序目录现有的`ClientConfig.ini`数据库连接，不提供连接设置入口；首次部署应在启动前准备连接配置。输入账号后会显示匹配的员工姓名，取消登录退出程序。认证采用只读查询，不修改账号错误次数、在线状态或密码。已核实的本机来源登录可在启动时自动采用；检测到多个登录来源时由用户选择，切换入口只推荐、不直接提交。采用已有登录后，来源暂时无法核实时工作台继续运行并在后台复核。10 分钟内核实到新账号时自动切换会话，期满仍未核实则直接退出。手动认证会话独立。数据库账号级在线机器、端口和在线标志不作为本机采用或恢复的条件，同账号在其他电脑登录或退出不影响本机来源会话。部署时须保证原程序与工作台同库，使用已核实版本，默认自动发现正在运行的来源程序 所在目录；`[Authentication] SourceDirectory` 非空时限制安装目录范围，留空或删除该项启用自动发现。


来源识别要求工作台与来源运行在同一 Windows 用户和会话中。版本或权限不匹配时改用手动登录；不需要安装额外服务。测试构建目录通常没有连接配置，不能直接用该目录启动来判断现场自动采用是否可用。来源目录自动发现设置示例（只有确需限制范围时填写路径）：

```ini
[Authentication]
SourceDirectory=
```

## 运行时依赖

- 目标 Windows 需安装 SQL Server ODBC 驱动（ODBC Driver 17/18 for SQL Server 或系统自带）
- Win32 主程序默认 `LIS_STATIC_MSVC_RUNTIME=ON`，VS 原生 Release 包不再需要额外携带 `MSVCP140.dll` / `VCRUNTIME140.dll`。
- 当前 Win32 目标按 Windows 7 兼容编译，CMake 固定 `WINVER/_WIN32_WINNT=0x0601`，并避免直接导入 Win8/Win10 专用入口。若目标机仍提示 `CreateFile2`、`GetSystemTimePreciseAsFileTime` 等入口点缺失，优先检查是否使用了 VS 2026 构建产物，或安装目录中是否混入了较新且不兼容 Win7 的第三方 DLL / MSVC 运行库。
- Qt 版需附带 Qt5Widgets.dll、Qt5Core.dll、Qt5Gui.dll 等（或用 `windeployqt` 自动收集）
- **Qwt**（趋势图渲染）：`qwt.dll` + `Qt5OpenGL.dll` 由 CMake post-build 自动复制到 exe 目录。
- MinGW 静态链接的 Win32 版无需额外 GCC 运行时

## 构建 Qwt

```powershell
# 1. 克隆源码
git clone https://git.code.sf.net/p/qwt/git C:\qwt-src
cd C:\qwt-src && git checkout qwt-6.3.0

# 2. 在 x64 Native Tools 终端编译
qmake qwt.pro
nmake

# 3. CMake 自动检测 C:\qwt-src 下的库和头文件
```

## 日期与当日修订版本

版本日期使用发布当天（项目按 Asia/Shanghai），首次发布为 `vYYYY.MM.DD`，后续依次 `.1`、`.2`。修订号为 1～999999999 的整数，不补零，不使用 `.0`；不修改已有标签或包内容。主程序、安装包、ZIP、manifest 和 Release 标签必须一致。

当前源码版本为 `v2026.12.17`，发布时使用同名标签。版本变化见 [CHANGELOG](../CHANGELOG.md)。打包前应重新构建，安装或替换前退出已有工作台进程。

旧的 `v2026.10.13`、`.14`、`.15` 按顺序作为 10 月 12 日修订 1～3 比较，原标签保留；这些标签已经占用，日后同日期发布应使用未占用的修订后缀。CI 显式将新 Release 标记为 Latest，确保固定 manifest URL 与 `make db-update-package` 获取本次发布。

仅接受三段版本的旧客户端和旧 Updater 首次迁移至日期修订版本时，需完整安装一次。Windows 发布脚本生成 manifest 的 `minUpdaterVersion` 为 `1.1.0`，macOS Makefile 沿用 `1.0.0` 声明，客户端与更新器兼容两种 manifest。发布脚本在事务内按日期及修订号比较并拒绝降级，兼容上述三项旧标识。上传时使用重新生成的完整上传目录。

### LIS 更新包解压修复

`v2026.12.09` 的 `Updater.exe` 自行解压 ZIP 并逐文件校验，解压成功后才开始备份和替换。数据库表结构和更新协议沿用现有版本。

旧版日志出现 `open zip or target folder failed` 时，先退出工作台并等待更新器退出，再运行本版或更新版本的完整安装包，选择原安装目录覆盖升级。也可从同版正式发布包取出 `Updater.exe`，替换原安装目录中的同名文件，再启动工作台重试。自动更新会跳过正在运行的更新器，受影响工作站需要通过上述方式先装上修复版。

验证自动更新时，LIS 已发布版本须高于本机版本。若已用完整安装包升级到本版，使用后续更高版本的测试包验证。安装成功后，`log/updater.log` 会记录 `update completed`，重启后的「关于」窗口应显示所安装的版本。

### LIS 更新器能力检查与恢复

旧版提示 `updater capability is missing` 表示新版本安装前的更新器探测失败。缺文件、Windows 拒绝启动、进程超时、加载依赖失败和协议不兼容都可能触发该提示。查看同一时段的工作台日志可定位新版探测原因。工作台按日记录 `update helper` 诊断，安装进程开始后另写 `log/updater.log`。

如果日志显示 `create_process win32=740`，说明 Windows 要求提升权限才允许启动旧更新器。新版 `Updater.exe` 已明确声明使用当前用户权限，仍需当前用户具备安装目录的写权限。

新版工作台在安装已校验的 LIS 更新包时，可修复本机缺失、无法加载或协议不兼容的 `Updater.exe`。更新包须通过大小与 SHA-256 校验，候选更新器须通过协议自检，随后在安装目录内替换同名文件。探测超时或系统拒绝执行时会保留原文件，并显示重试或排查提示。修复失败时，工作台日志中的 `repair_failed` 会记录具体环节。仍在运行旧版工作台且被旧提示挡住的机器需用完整安装包覆盖升级，才能使用新的恢复逻辑。

### 发布阶段 SQL 错误 195

SQL Server 2012 及以上仍可能承载旧兼容级别数据库。发布工具使用 `TRY_CAST` 校验无分隔的 `YYYYMMDD` 日期，不要求提高数据库兼容级别，不修改数据库结构。遇到旧工具的 SQL 错误 195，请保留已上传的暂存记录，重新生成整个上传目录后重试：

```bash
# 原输出目录存在时，先将其移走保存；生成器不会覆盖已有目录。
make db-update-package RELEASE=v2026.10.12.4
```

将整个目录复制到上传电脑，使用原命令重试；版本、哈希和元数据一致时复用已上传记录并重新读回校验。若要测试当前软件版本，使用不带 RELEASE 的 `make db-update-package` 获取最新发布。只需更新上传材料即可恢复旧包发布，客户端无需为此先重新安装。

### LIS 更新与普通查询采用同一连接策略

从 `v2026.10.13.3` 起，LIS 更新与普通查询共用连接参数、驱动候选和本次运行中的成功连接缓存：优先使用已成功的候选，否则依次尝试 ODBC 18、ODBC 17、Windows `SQL Server`。现代候选保留原有 `TrustServerCertificate=Yes`，旧驱动不附加该参数，所有候选均不额外指定 Encrypt。实际是否加密取决于驱动默认值和服务器设置，可能未加密；哈希与 ZIP 校验不代替传输加密。

更新仍建立独立只读连接，不占用业务查询的连接对象，只读取更新表。连接与查询超时、取消、分块下载及大小／SHA-256／ZIP 校验保留。客户端旧 `[Update] TrustServerCertificate` 不再单独改变 LIS 更新参数；上传工具仍始终加密并保留默认信任和严格验证开关。

在 `10.12.5` 等旧版上因强制加密而无法取得更新的电脑，本次先用完整安装包升级，再测试后续更高版本的 LIS 更新。普通查询能正常连接的现有环境不再额外要求安装现代驱动；若采用现代驱动，仍须选适配其 Windows 和程序位数的版本。

- [微软 ODBC 驱动下载](https://learn.microsoft.com/en-us/sql/connect/odbc/download-odbc-driver-for-sql-server)
- [Windows 与驱动版本支持矩阵](https://learn.microsoft.com/en-us/sql/connect/odbc/windows/system-requirements-installation-and-driver-files)
