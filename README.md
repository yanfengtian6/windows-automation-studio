# Windows Automation Studio

**通用 Windows 桌面自动化平台**

面向工业软件、仪器控制、自动化测试及通用桌面应用的可配置、可扩展、可验证的 Windows 自动化解决方案。

## 1. 项目简介

Windows Automation Studio 是一个以 C++ 为核心开发的 Windows 桌面自动化平台。

项目旨在解决传统 Windows 软件缺少开放接口、无法直接进行程序化控制的问题，通过控件识别、元素定位、动作执行、流程编排、状态回读和远程通信，实现对现有桌面软件的自动化操作。

平台不依赖目标软件提供专用 SDK、源代码或通信接口，尽可能通过 Windows 系统提供的标准自动化能力完成操作。

本项目不是针对某一款软件开发的专用点击工具，而是面向多种应用场景的通用自动化基础平台。

## 2. 设计目标

- 通用化：支持不同类型的 Windows 桌面应用。
- 配置化：通过元素定义和流程配置实现业务自动化，减少重复开发。
- 模块化：自动化核心、流程引擎、通信服务和用户界面相互解耦。
- 可扩展：支持新增自动化驱动、动作类型、通信方式和业务模块。
- 可验证：通过实际状态回读确认操作结果，而不是仅判断点击是否成功。
- 高可靠：支持超时、取消、异常处理、任务恢复和执行诊断。
- 兼容性：以 Windows 7 SP1 x86 为最低兼容目标，逐步覆盖 Windows 10 和 Windows 11。
- 独立部署：支持离线运行，不强制依赖互联网或云端服务。
- 长期维护：统一代码基线、标准化接口、版本化协议和持续回归测试。

## 3. 应用场景

|应用方向|典型场景|
|---|---|
|仪器控制|仪器软件参数设置、文件加载、状态读取|
|自动化测试|测试流程执行、场景切换、结果验证|
|工业软件|上位机操作、设备状态监测、数据读取|
|老旧软件|无开放接口的软件自动化改造|
|办公自动化|文件导入导出、重复操作、批量处理|
|系统集成|通过标准通信接口接入第三方自动化系统|

## 4. 核心能力规划

### 4.1 控件识别

- Windows UI Automation（UIA）
- Win32 控件识别
- Microsoft Active Accessibility（MSAA）
- 控件树浏览
- 鼠标拾取控件
- 控件属性读取
- 多条件组合定位

### 4.2 自动化操作

- 鼠标单击、双击、右击及拖拽
- 键盘输入及快捷键
- 菜单和树形节点操作
- 输入框读写
- 窗口查找与管理
- 控件状态读取
- 文件选择及加载
- 动态坐标计算

### 4.3 流程执行

- 自动化流程配置
- 输入与输出参数
- 顺序执行
- 条件分支
- 循环与子流程
- 前置条件检查
- 操作结果验证
- 超时与安全重试
- 任务取消与异常处理

### 4.4 可视化管理

- 自动化项目管理
- 元素资源管理
- 控件探测工具
- 流程编辑器
- 流程录制
- 单步调试
- 实时运行监控
- 历史记录与故障诊断

### 4.5 远程控制

- TCP 通信接口
- 本地 IPC 通信
- 标准化任务请求与响应
- 任务状态查询
- 任务取消
- 执行结果返回
- 请求去重
- 访问权限控制

## 5. 产品组成

|组件|主要职责|
|---|---|
|Automation Studio|可视化配置、流程编辑、调试及监控|
|Automation Agent|任务管理、远程通信及运行状态管理|
|Automation Worker|独立执行自动化流程及系统控件操作|
|Automation CLI|命令行调用与开发调试|
|Automation SDK|面向第三方软件的集成接口|

所有组件共用统一的自动化核心和标准数据模型。

## 6. 总体架构

```text
Studio / TCP Client / CLI / SDK
                |
        Application Services
                |
           Task Manager
                |
         Workflow Engine
                |
         Automation Core
                |
    Windows Automation Providers
                |
      UIA / Win32 / MSAA / Input
                |
        Windows Applications
```

平台采用分层架构和模块化设计。

业务流程与目标软件的具体操作逻辑通过独立项目配置管理，不直接耦合到自动化核心。

详细设计参见后续架构设计文档。

## 7. 技术路线

|技术项目|规划方案|
|---|---|
|核心开发语言|C++17|
|构建系统|CMake|
|编译工具链|Microsoft Visual C++|
|桌面界面|原生 Win32，界面与核心解耦|
|主要自动化技术|Microsoft UI Automation|
|辅助自动化技术|Win32、MSAA、SendInput|
|网络通信|Winsock TCP|
|本地通信|Named Pipe|
|数据交换|UTF-8 JSON|
|配置存储|JSON|
|运行数据存储|SQLite（候选方案）|
|编译架构|x86 / x64|
|部署方式|本地独立部署|

具体依赖版本和编译工具链以兼容性验证结果为准。

## 8. 系统兼容性目标

|操作系统|架构|支持优先级|
|---|---|---|
|Windows 7 SP1|x86|P0|
|Windows 10|x64，运行 x86 程序|P0|
|Windows 10|x86 / x64|P1|
|Windows 11|x64|P1|
|Windows 7 SP1|x64|P2|

项目采用统一源码和系统能力检测机制，不为不同 Windows 版本维护独立业务代码。

以上为规划支持目标，实际兼容性以测试报告为准。

## 9. 核心架构原则

1. 自动化核心不依赖用户界面和网络通信。
2. 具体业务逻辑不进入通用核心模块。
3. 元素定位与动作执行相互独立。
4. 自动化驱动通过标准接口扩展。
5. 任务状态由统一管理模块负责。
6. 自动化执行与管理进程相互隔离。
7. 操作成功与业务成功严格区分。
8. 配置、流程及通信协议支持版本管理。
9. 未确认执行结果的操作不得盲目重试。
10. 所有第三方依赖必须满足项目许可证及兼容性要求。
11. 优先使用成熟、可靠的技术，避免重复建设。
12. 架构统一规划，功能按实际需求分阶段实现。

## 10. 开发路线

### V1 — 确定性桌面自动化

完成 Windows 自动化核心、控件探测、元素定位、基础动作、流程执行、状态回读、远程通信及基础可视化管理。

### V2 — 可扩展自动化开发平台

完善流程录制、流程模板、子流程、扩展动作及 SDK。

### V3 — 混合识别自动化

按实际需求扩展图像匹配、OCR 和特殊控件识别能力。

### V4 — 多设备自动化管理

扩展多 Agent 管理、集中调度、远程部署及设备状态监控。

### V5 — 智能自动化（可选）

探索 AI 辅助流程生成、自然语言配置和异常诊断。

AI 作为辅助能力，不替代确定性执行引擎及安全权限管理。

## 11. 当前项目状态

首个公开版本为 v0.1.0，包含已验收的 S3 功能和旧任务恢复修复。Windows 11 用户可下载对应架构的 ZIP，解压后运行 `AutomationStudio.exe`。[GitHub 发布页](https://github.com/yanfengtian6/windows-automation-studio/releases/tag/v0.1.0) · [使用手册](docs/USER-GUIDE.md)

当前优先目标：

- 建立项目架构及开发规范。
- 验证 Windows 7 SP1 x86 编译和运行环境。
- 验证 UI Automation 控件识别、动作执行及状态回读。
- 建立可独立运行的模拟目标软件和自动化测试体系。
- 完成首个真实业务场景的端到端验证。

本文描述的功能为项目规划，不代表所有功能已经实现。

### S0 技术验证

使用 Windows PowerShell 5.1，在仓库根目录和已解锁的交互桌面运行以下命令。构建候选为 VS 2022 Build Tools、MSVC v143 14.44.35207、Windows SDK 10.0.26100.0 和 CMake 3.27 或更新版本。默认编译并行数为 2。

    .\scripts\check-environment.ps1
    .\scripts\run-s0-tests.ps1

仅构建可分别运行 scripts/build-x86.ps1 和 scripts/build-x64.ps1。两者默认构建 Debug、Release。测试脚本支持 -Architecture、-Configuration、-NoBuild 和 -SkipInput。

S0 的两个可执行文件位于 out/架构/配置/。可手动打开 AutomationMockTarget.exe 观察参数编辑值、生效值、延迟应用、运行结果、重复名称、菜单、对话框和模拟无响应。测试脚本从同目录启动 AutomationS0Probe.exe，为每个桌面用例创建独立模拟目标。执行输入测试期间请保持桌面空闲。多屏测试需要至少两个显示器，150% 测试需要 DPI 为 144 的显示器。

每次运行在 out/reports 下建立报告目录，保存 report.json、summary.txt、构建日志、探针输出和 PE 审查记录。运行结果区分 PASS、FAIL、NOT_RUN，Windows 7 静态检查和实机运行分别记录。S0 探针只处理合成数据，TCP 仅绑定回环地址。

必测项目在报告中标记 required，未执行时验收结论为 INCOMPLETE，脚本返回 2。实际失败返回 1。使用 -NoBuild 或 -SkipInput 可复查子集，跳过的必测项仍会进入报告。Windows 7、Windows 10 实机及缺少设备时的多屏用例允许延期。

### S1 最小工具

在仓库根目录、已解锁的 Windows 11 桌面运行以下命令。使用 S0 的原工具链，默认构建 x86、x64 的 Debug 和 Release。自动化桌面验收使用 1920×1080、150% 缩放。

    .\scripts\run-s1-tests.ps1
    .\scripts\run-s0-tests.ps1

S1 报告位于 out/s1-reports 下。它包含三进程集成用例、静态导入报告和合成任务快照。执行前关闭同一桌面已有的 Agent 实例，测试会启动和清理各自的 Agent、Worker、Studio 与模拟目标。

#### 人工验收

1. 从同一个 out/架构/配置/ 目录启动 AutomationMockTarget.exe 和 AutomationStudio.exe。Studio 自动连接或启动同目录的 AutomationAgent.exe，Agent 在执行或探测时启动 AutomationWorker.exe。
2. 点击「刷新窗口」，输入 AutomationMockTarget 或 PID 筛选，再选择模拟目标。展开控件树。可按名称或 AutomationId 搜索，右侧显示当前控件的属性、读取状态和支持的模式。
3. 点击「拾取控件」，把鼠标移到模拟目标的 Parameter 输入框上，按 F8 确认。按 Esc 可退出。点「高亮控件」核对边界，高亮会自动消失，也可再次点击关闭。
4. 为输入框起名 Frequency 并点击「保存元素」。用控件树分别保存 Apply 按钮和只读 Applied value，命名为 Apply 与 Applied。
5. 在已保存元素中选择 Frequency。动作选 SetValue，参数填 1575.42。选择 Apply 元素和独立验证元素 Applied，填写预期生效值 1575.42，点击「提交任务」。查看日志中的动作记录、验证以及实际生效值。
6. 关闭并重启模拟目标。刷新窗口并选择新的进程实例，重新选择已保存的 Frequency、Apply 和 Applied，应用另一个值。旧窗口实例引用随重建或重启失效，持久化定位规则仍可在新实例上匹配。
7. 可用定位规则 { "v": 1, "candidates": [[{ "name": "Duplicate", "type": 50000 }]] } 执行「验证规则」核对歧义拒绝。资源区可编辑规则、切换已保存元素或删除资源。

Agent 的任务记录与 Studio 的元素资源分别保存于当前用户的 WindowsAutomationStudio 本地应用数据目录。正式任务可独立于 Studio 窗口运行。桌面资源遇到未知动作或清理失败会隔离，Agent 重启后沿用保守状态。S1 仅使用本地 Named Pipe。

使用 Click、DoubleClick 或 SendKeys 时，可勾选「先激活目标窗口」。Studio 在用户发起操作时将前台权限委托给正式进程，最终能否切换前台仍由 Windows 决定。SendKeys 参数为 Unicode 文本。发送前会复核窗口、命中位置或焦点。

### S1.1 可靠性整改

验证会记录操作前后读值。启动、切换等动作需要观察到本次状态变化。显式选中「已满足则跳过设置」只适用于幂等 SetValue。验证元素选定后可按实际支持的属性选择等于、不等于、包含、数值范围或变化。数值范围填写 JSON 数组，例如 [1500, 1600]。

Studio 在发送前写入请求 ID 和完整请求。重开后自动查询同一 ID。Agent 查无记录时，可选择「放弃等待」或「重发原请求」。放弃前重新查询，仍查无记录时保留原请求备查，并释放本地待确认槽位。终态任务归档后可通过「查任务」按 ID 查询，归档记录仍参与请求去重。

通过「查看隔离」检查关联任务、Worker、业务状态和清理证据。输入复核原因后点「复核解除」，选择由 Worker 回读控件并确认，或确认已经人工核实外部业务状态。Agent 仍须确认旧进程及 Job 树退出、桌面可用和输入空闲，才会持久化解除隔离。

### S2 项目与顺序流程

在 Windows 11 的已解锁桌面运行以下命令。测试期间保持桌面空闲，关闭已有的 Agent 和记事本窗口。S2 脚本执行 S1、S1.1、S2 回归及对应静态导入检查，S0 探针由 S0 脚本运行。实际报告保存在 `out/s2-reports` 和 `out/reports`。

```powershell
.\scripts\check-environment.ps1
.\scripts\run-s0-tests.ps1
.\scripts\run-s2-tests.ps1
.\scripts\package-s2.ps1 -S0Report <S0的report.json> -S2Report <S2的report.json>
```

本地候选目录为 `out/releases/v0.2.0/<提交前12位>/`。其中 `x86`、`x64` 分别包含同架构的 AutomationStudio、AutomationAgent、AutomationWorker 和 AutomationMockTarget，目录根包含合成示例、测试报告和 SHA-256 产物清单。Debug 和 Release 构建仍可在 `out/<架构>/<配置>/` 查找。

#### 人工验收流程

1. 从同一架构目录启动 `AutomationMockTarget.exe` 和 `AutomationStudio.exe`。点击「项目与流程」，通过「打开」选择仓库的 [mock-project.json](examples/mock-project.json) 或候选目录里的同名文件。
2. 选择 `apply-frequency` 流程，再选择定位频率输入框的步骤，点击「验证选中步骤」。查看 Studio 日志中的控件回读。选中步骤后可修改动作、元素及 ID、参数、等待和输出，点击「应用编辑」保存当前步骤。步骤可新建、删除和移动。修改项目元素资源后可点击「同步元素」刷新下拉选项。
3. 在「本次运行输入」填入 `{"frequency":1575.42}`，点击「运行流程」。查看进度、耗时、实际输出和验证结果，核对模拟目标的 Applied value。可在模拟目标打开 Delay apply，验证运行会等待实际参数变化。
4. 使用「另存」保存自己的项目副本，随后可导出并用「导入」重新打开。关闭并重新启动模拟目标，再用同一项目和 `{"frequency":1234.56}` 执行。确认输出与新实例的 Applied value 一致。多个目标窗口匹配时，Agent 会返回歧义错误。
5. 关闭模拟目标后提交含 WaitWindow 的流程，并在窗口等待期间点击「取消任务」。核对没有派发后续操作。可重新运行并保持目标关闭，检查超时和日志。

项目文件采用 UTF-8 JSON。项目保存目标可执行文件名、窗口类、可选标题片段、元素定位规则及流程。流程通过元素名引用定位规则，通过 `{"input":"frequency"}` 或 `{"output":"previous"}` 引用输入和先前读值。需要把数字用于文本比较时可显式附加 `"as":"text"`。WaitChange 可以用先前步骤输出作为基线。已提交任务使用受理时的配置快照。

真实应用回归使用当前 Windows 自带的记事本和专用临时文件。它从 UIA 控件发现稳定定位规则，在两次进程实例中复用同一项目，保存后直接读取 UTF-8 文件确认实际结果。该用例生成的专用项目和两轮结果保存在 S2 报告目录的 `x64-Release-workflow-notepad`。工业软件、Windows 7 SP1 和 Windows 10 实机、多显示器仍待验证。

### S3 平台候选版本

手册包含启动程序、拾取控件、运行示例、核对生效值和查看任务历史的完整步骤。[S3 使用手册](docs/USER-GUIDE.md)

在已解锁的 Windows 11 桌面运行 `.\scripts\run-s3-tests.ps1`。它依次执行 S0 和 S1～S3 回归并检查 x86、x64 的 Debug 和 Release 导入。报告分别写入 `out/reports` 和 `out/s3-reports`。使用 `scripts/package-s3.ps1` 的 `-S0Report` 与 `-S3Report` 参数传入同一干净提交的报告，生成 `out/releases/v<版本>/<提交前 12 位>/` 下的免安装 ZIP 和 SHA-256 清单。

版本 2 项目支持 If、Repeat、While、Group 及 SetLocal。条件支持显式字符串、数值与布尔比较，以及 All、Any、Not 组合。整数与浮点数按数值比较，字符串和数字使用各自类型。条件缺少值或类型不匹配时停止。固定循环及有界条件循环最多八次，流程配置最多四层嵌套，展开后最多 32 步。While 达到上限且条件仍为真时以 LoopLimit 结束。版本 1 的顺序项目继续使用原格式。

Agent 的队列最多保留 16 个等待任务。同一桌面执行一个任务。任务详情和历史由 Agent 提供。发生持久化异常时停止新派发，随后通过历史和隔离记录核实原请求。重启恢复将未开始的任务标记中断并保留原 ID。

#### 人工验收

1. 启动同一架构目录的 `AutomationMockTarget.exe` 和 `AutomationStudio.exe`。在「项目与流程」打开 [platform-project.json](examples/platform-project.json)。
2. 使用 `{"frequency":1575.42,"applyChanges":false}` 运行，确认只读取实际值。再把 `applyChanges` 改为 `true`，确认生效值和流程输出一致。选中 Repeat 步骤可修改次数并单步验证配置。选中普通控件步骤可预检实时定位。
3. 打开「队列与历史」查看 Agent 状态、业务证据和逐步记录。可取消选中的排队或活动任务。隔离记录通过现有复核入口查看，解除前需要明确确认设备及外部业务安全。
4. 在可执行文件目录运行 `.\AutomationCLI.exe help`，查看 version、status、validate、submit、query、cancel、history、isolation 的 JSON 接口。提交使用稳定 ID；`--wait` 达到客户端上限时，可用原 ID 查询任务。

TCP 启用时使用 `AutomationAgent.exe --tcp-port 0 --catalog <本地目录文件>`。目录文件的 `v` 为 1，`projects` 中每个条目包含完整 `project` 与允许的 `flows` 名单。CLI 用 `--tcp` 选择回环入口，并以目录中的项目 ID 提交。协议细节见 [S3 回环 TCP 协议](docs/TCP-PROTOCOL.md)。

整机重启用例独立取证。先执行 `scripts/check-s3-windows-restart.ps1 -Prepare` 并保存输出的目录。完成 Windows 重启并登录后，以 `-Verify -StateDirectory` 传入该目录。通过后可把 `restart-report.json` 作为 `run-s3-tests.ps1 -RestartEvidence` 的输入。脚本分别记录实际 Windows 启动时间和 Agent 恢复结果。

## 12. 安全与隐私

- 支持完全离线运行。
- 默认在本地保存配置、日志及诊断数据。
- 不主动上传目标软件截图或控件信息。
- 远程接口必须具备访问控制。
- 默认不开放任意系统命令执行能力。
- 不绕过操作系统权限及安全边界。
- 不在公开代码仓库中保存客户数据、内部软件或敏感业务配置。

## 13. 许可证

项目许可证及商业授权方式待正式确定。

第三方依赖的许可证信息将独立记录和维护。
