# 开发路线与验收

以 [README](../README.md) 和 [总体架构](ARCHITECTURE.md) 为基线。先验证技术，再交付最小可用工具，按实际需求扩展。

| 阶段 | 交付内容 | 通过条件 |
|---|---|---|
| S0 技术验证 | 最小 CMake/C++17 工程、原生 Win32 模拟目标、系统能力探针和构建测试脚本 | 当前验收覆盖 S0-A、S0-B。S0-C 在正式宣称对应系统兼容前完成 |
| S1 最小工具 | UIA 控件树、拾取、定位、读写、点击、状态验证；逐步建立 Studio/Agent/Worker 边界 | 模拟目标端到端操作成功；重复匹配拒绝、假回显不误报成功；Worker 受监管，调试与执行不冲突 |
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
- [ ] S1 最小工具
- [ ] S2 真实场景
- [ ] S3 V1 平台化

S0 产物和运行方式见 [README](../README.md#s0-技术验证)。S0 静态结论覆盖当前探针，正式产品的工具链和第三方依赖仍需独立审查。
