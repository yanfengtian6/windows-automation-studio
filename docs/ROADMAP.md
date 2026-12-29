# 开发路线与验收

以 [README](../README.md) 和 [总体架构](ARCHITECTURE.md) 为基线。先验证技术，再交付最小可用工具，按实际需求扩展。

| 阶段 | 交付内容 | 通过条件 |
|---|---|---|
| S0 技术验证 | 最小 CMake/C++17 工程、原生 Win32 模拟目标、系统能力探针和构建测试脚本 | 当前验收覆盖 S0-A、S0-B。S0-C 在正式宣称对应系统兼容前完成 |
| S1 最小工具 | 原生 Studio、Agent、Worker，UIA 控件树、拾取、高亮、元素规则、基础动作和最小任务持久化 | 模拟目标端到端操作成功，重复匹配拒绝，独立回读验证业务状态。Worker 受监管，调试与执行互斥，重启保留未知动作和资源隔离 |
| S1.1 可靠性整改 | 前后状态证据、提交日志、任务归档、隔离复核及 IPC 身份校验 | 四种构建的 S0、S1 和 S1.1 必测通过后合并 main |
| S2 真实场景 | 本地项目配置、基础顺序流程、一个实际软件的自动化闭环 | 在授权的本地环境完成参数设置、执行及独立状态验证；记录限制；不上传客户资料 |
| S3 V1 平台化 | 条件、有限循环、任务排队、持久化、取消、超时、恢复、CLI、基础 Studio 和安全 TCP | 通过架构第 9 节故障测试；重复请求不重复执行，未知动作不重放，清理失败隔离资源；认证及受保护传输通过后才启用远程控制 |
| 后续 V2–V5 | 按需求扩展录制、模板、SDK、图像/OCR、多 Agent、可选 AI | 每项有明确使用场景、兼容性与回归验收 |

## S0 验收

| 验收项 | 范围 | 阶段 |
|---|---|---|
| S0-A · Windows 11 实际编译与运行 | x86、x64 的 Debug、Release 构建。运行模拟目标与 UIA、Win32、MSAA、SendInput、Job Object、Named Pipe、回环 TCP 探针。记录 150% 缩放和多屏等环境条件 | 当前 |
| S0-B · Windows 7 静态兼容性 | 检查工具链、SDK 和静态运行库。审查两种架构各构建配置的 PE 标头、导入名称及序号、系统 DLL 和传递依赖、较新 API 的运行时能力探测 | 当前 |
| S0-C · Windows 7、Windows 10 实机 | 优先 Windows 7 SP1 x86 和 Windows 10 x64 上的 x86 程序。记录补丁、加载结果、桌面驱动、DPI、Job 和通信运行结果 | 后续，正式宣称对应系统兼容前完成 |

### S0-A 本地验收记录

- 环境为 Windows 11 x64 26H2，构建号 26300.10251。使用 VS 2022 Build Tools 17.14.37411.7、MSVC 14.44.35207（编译器 19.44.35228.0）、SDK 10.0.26100.0、CMake 4.3.3、Git 2.32.0.windows.2 及 PowerShell 5.1。使用 README 中的一键脚本，总计四种构建配置。
- x86、x64 的 Debug、Release 均构建并运行。Windows 11 的 96 个运行用例结果为 92 PASS、0 FAIL、4 NOT_RUN。四种配置均验证模拟目标、UIA 多条件定位和实际状态回读、Win32 及 MSAA、144 DPI 下的输入、Worker 清理、Named Pipe 和回环 TCP。当前只有一个显示器，多屏场景为 NOT_RUN。
- 模拟目标的 Win32 ComboBox 未暴露 UIA Selection。UIA 用 ListView 验证 Selection 与 SelectionItem，Win32 消息验证 ComboBox 和 RadioButton 的选中状态以及标准 Edit、Button、菜单和对话框。Win32 对 ListView 与 TreeView 使用项数消息，项文本可通过具体控件提供者的可访问性接口读取。MSAA 验证了标准按钮的角色、名称及默认动作和 Edit 值读取。
- Windows 11 上外部 Job 中成功嵌套 Worker Job。另用 Job 进程数上限强制绑定失败，核实 Worker 在恢复前退出。Windows 7 的外部 Job 行为留给 S0-C。
- 一键报告的 gitHead 字段记录用于该次验证的 Git SHA，sourceHasChanges 字段记录工作区是否有未提交源码。

### S0-B 静态审查记录

- 按微软的桌面目标矩阵选择本机 v143。微软从 Visual Studio 2026 工具链起提高 Windows 目标下限，因此 S0 脚本固定 14.44.35207 和 SDK 10.0.26100.0。项目设定 WINVER、_WIN32_WINNT 为 0x0601，实测四种配置的 PE 系统及子系统版本均为 6.01。[VS 2022 目标平台](https://learn.microsoft.com/en-us/visualstudio/releases/2022/compatibility)，[MSVC 目标变化](https://learn.microsoft.com/en-us/cpp/porting/features-deprecated-in-visual-studio#support-for-windows-7-8-and-81-for-microsoft-c-build-tools)
- 用 DUMPBIN 检查 8 个 EXE 的机器类型、导入名称和序号。直接依赖均为 Windows 自带 DLL。Debug 使用 /MTd，Release 使用 /MT，未发现 VC Runtime、MSVC STL、UCRT 的动态导入、延迟导入或随程序部署的 DLL。系统传递依赖包括 KernelBase、NTDLL、RPC、传统系统 MSVCRT 等，UIA 由系统 COM 类装载，通用控件 v6 由清单选择。没有第三方运行依赖。[UCRT 部署](https://learn.microsoft.com/en-us/cpp/windows/universal-crt-deployment)，[Windows 7 系统 DLL 静态链接资料](https://win7dll.nirsoft.net/)，[x64 RTL 转发资料](https://www.geoffchappell.com/studies/windows/win32/apisetschema/api/ms/win/core/rtlsupport/l1-1-0.htm)
- 对照 Windows 7 导出资料建立 cmake/win7-imports.psd1。脚本对新增或未识别导入报 FAIL，须审查后更新基线。项目的 GetDpiForWindow 仅在运行时存在时调用，Windows 7 路径使用系统 DPI。已检查本机 SDK 与工具集中的 UCRT、VCRuntime 及 STL 动态加载回退源码，例如高精度系统时钟不可用时回退至 GetSystemTimeAsFileTime。[Windows 7 导出参考](https://www.frankcheng.com/win32/win7.htm)，[GetDpiForWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getdpiforwindow)
- 当前审查覆盖程序的静态导入和部署依赖。公开导出与依赖资料含 Windows 7 RC 数据，具体 SP1 补丁级的系统 DLL 转发、COM 装载和 CRT 初始化路径未在 Windows 7 实机核实，留给 S0-C。

### S1 起的 S0 回归门禁

S0 探针的监督进程将整棵测试进程树绑定到 Kill-on-close Job，异常、超时或遗留子进程均执行有界终止并检查活动进程数。必测项目 NOT_RUN 时验收为 INCOMPLETE。单独回归验证延期、缺失必测项目、失败状态和超时子进程清理。

## S1 验收

- 三个正式 EXE 通过限定同用户、会话和完整性级别的 Named Pipe 通信。Worker 在 Job 中挂起创建后绑定，使用限定继承的已连接私有管道。Studio 用后台请求刷新界面。正式动作前由 Agent 落盘执行意图并发出单次许可。
- 评估了 SQLite 的本地事务和公共领域许可。S1 当前记录由单进程写入，每个请求的去重、快照、许可和结果可以放在同一个原子替换文件中，因此采用 Windows 文件 API。后续引入数据库时仍需单独验证具体版本及部署目标。[SQLite 官方许可](https://sqlite.org/copyright.html)
- Windows 7 静态检查扩展到 S1 的三个正式 EXE 和集成测试程序。能力检测保留 S0 的 DPI 回退。Windows 7 SP1、Windows 10 实机与多屏验证继续延期。
- Windows 11 x64 26H2 的 x86 和 x64 Debug、Release 均通过本地构建。四种配置各跑七组 S1 集成回归，覆盖 Studio 到模拟目标的正式操作链、同进程窗口重建、目标重启、十项动作、歧义和回显拒绝、Studio 退出、Worker 崩溃及阻塞、Agent 重启、取消、目标丢失和清理失败隔离。高亮在 1920×1080、144 DPI 下验证，命中测试点仍能到达模拟控件。
- S1 每桌面受理一个执行或检查会话，资源已占用时返回 Busy。元素树按 24 项分页，搜索和定位有限额。验证结果和操作步骤见 [README](../README.md#s1-最小工具)。

## S1.1 验收

- 本地验收基线和远端 main 快进提交均为 `48797eed94815529d73d20de2946005ca459f868`。
- Windows 11 上 x86、x64 的 Debug、Release 均构建通过。S0 为 110 PASS、0 FAIL、6 NOT_RUN，S1 与 S1.1 为 69 PASS、0 FAIL、3 NOT_RUN。统计包括环境、构建、静态和运行项目。
- 新增实测覆盖操作前状态、重复启动、响应丢失与重连、270 条旧历史归档、重启后去重、隔离复核及低完整性 IPC 拒绝。Windows 7 SP1、Windows 10 实机及多显示器继续延期。

## S2 验收

- 四种构建分别运行合成流程、异常流程和 Studio 项目编辑测试。真实应用用例在 x64 Release 运行，使用记事本的专用临时文档，核实新进程中的定位规则复用和实际文件内容。
- Windows 7 静态检查覆盖新增的系统导入和四种构建。项目文件对话框从 Windows 自带 Comdlg32 直接导入，相关 API 的最低客户端均早于 Windows 7。[打开对话框](https://learn.microsoft.com/en-us/windows/win32/api/commdlg/nf-commdlg-getopenfilenamew)、[保存对话框](https://learn.microsoft.com/en-us/windows/win32/api/commdlg/nf-commdlg-getsavefilenamew)、[对话框错误](https://learn.microsoft.com/en-us/windows/win32/api/commdlg/nf-commdlg-commdlgextendederror)。
- 工业软件需按实际应用独立验收。候选版本操作和报告路径见 [README](../README.md#s2-项目与顺序流程)。

## S3 验收

- S3-01 整改提交 `1764bb0d61ac074ba74e82411e21cb1b93b75bbd` 的 S0 回归为 110 PASS、0 FAIL、6 NOT_RUN，S1～S2 联合门禁为 91 PASS、0 FAIL、4 NOT_RUN。此提交作为 S3 独立分支的基线。
- 核对条件分支、有限循环、FIFO、跨客户端去重、权限拒绝、持久化故障与恢复，以及追加的 Studio 队列界面。原生界面验收使用 1920×1080、150% 缩放。
- 用户确认 v0.3.0 候选通过 S3 人工验收。对应代码提交为 `421a0b5ebd3c2e10b55d2f25ce9b6ad7b28c0cd0`。本地候选目录为 `out/releases/v0.3.0/421a0b5ebd3c/`，包含 x86、x64 Release 程序、合成项目、两份测试报告与 SHA-256 清单。[模拟软件使用手册](USER-GUIDE.md)
- 候选报告来自上述干净提交。Windows 11 本地门禁覆盖 x86、x64 的 Debug 和 Release、模拟目标、记事本和 Windows 7 静态导入检查。S0 回归为 110 PASS、0 FAIL、6 NOT_RUN，S1～S3 联合门禁为 127 PASS、0 FAIL、6 NOT_RUN。
- Windows 7 SP1 和 Windows 10 实机、多显示器、工业软件、整机重启和局域网加密传输仍为 NOT_RUN。Agent 进程异常退出后的恢复已验证。整机重启单独取证，Windows 系统兼容性按对应实机结果确认。
- 旧请求恢复修复已在 Windows 11 的 x86、x64 Release 上验证。两种构建均覆盖 Agent 查无原请求、确认后保留原请求并解除等待、断线恢复及模拟目标流程。Studio 的 Windows 7 静态导入检查通过。
- 首个公开版本从 `v0.1.0` 开始，包含 S3 和旧请求恢复修复。`v0.3.0` 是此前的本地候选标识。公开版本使用 Git 标签和带版本号的 x86、x64 ZIP。

## 实施约束

- 通过 S0-A、S0-B 后可开始 S1。设备或环境缺失的场景逐项记录 NOT_RUN 和原因，S0-C 延后不阻塞初期开发。系统兼容性结论以对应真实环境的运行结果为准。P1/P2 系统矩阵按总体架构逐步覆盖。
- S0 可使用隔离的技术探针，不作为正式执行入口。S1 起正式操作统一经 Agent；有副作用的动作必须遵守持久化意图、单次许可及验证规则，必要的最小持久化不得推迟到 S3。
- S3 完善完整运行历史、恢复和远程接口；此前不开放未经验证的远程执行能力。
- 每阶段先完成最小可运行闭环，再扩展功能。不得以减少代码为由绕过安全、资源隔离或结果验证。
- 每阶段记录实际构建命令、测试环境、结果、未通过项及提交 SHA。失败或未执行的测试不得标记通过。
- 文档以 README、ARCHITECTURE、ROADMAP、AGENTS 为主；协议、兼容性记录、第三方声明等随实际开发按需补充，不提前建立空文档。

## 当前进度

- [x] README 与总体架构设计
- [x] S0-A、S0-B 当前阶段验收。多屏因设备条件未运行
- [ ] S0-C Windows 7 SP1、Windows 10 实机验证
- [x] S1 与 S1.1 本地自动化验收，已合入 main
- [ ] S2 真实场景人工验收
- [x] S3 V1 平台化，本地门禁及人工验收通过

S0 产物和运行方式见 [README](../README.md#s0-技术验证)。S0 静态结论覆盖当前探针，正式产品的工具链和第三方依赖仍需独立审查。
