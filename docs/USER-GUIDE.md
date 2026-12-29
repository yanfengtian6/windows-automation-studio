# Windows Automation Studio v0.1.0 使用手册

本手册使用自带的模拟软件。照着做一遍，你可以识别目标控件、运行流程、从目标读回实际生效值，并在任务历史中核对结果。

## 1. 启动模拟软件和 Studio

1. 从发布页下载 ZIP。64 位 Windows 11 选 `WindowsAutomationStudio-v0.1.0-windows-x64.zip`。需要 32 位程序时选文件名以 `windows-x86.zip` 结尾的版本。右键 ZIP，选择「全部解压缩」。[GitHub 发布页](https://github.com/yanfengtian6/windows-automation-studio/releases/tag/v0.1.0)
2. 打开解压后的文件夹，双击 `AutomationMockTarget.exe`，再双击 `AutomationStudio.exe`。保留同目录的 Agent 和 Worker。
3. 等 Studio 顶部显示「Agent 已连接」。Studio 会连接或启动同目录的 Agent，Worker 会在需要时由 Agent 启动。练习时只打开一个模拟目标窗口。
4. 保持桌面解锁。流程运行期间，把鼠标和键盘留给程序，先等任务结束再切换窗口或手动修改目标。

模拟目标窗口标题是 **Automation Mock Target**。下面三个控件会用到。

| 控件 | 作用 |
| --- | --- |
| **Parameter** | 可编辑的参数。刚启动时为 `1`。 |
| **Apply** | 把当前编辑值应用到模拟设备。 |
| **Applied value** | 模拟设备实际生效的值。刚启动时为 `1`。 |

可先在模拟窗口里手动试一次。把 **Parameter** 改为 `1200`，观察 **Applied value** 仍是 `1`。点击 **Apply** 后，**Applied value** 变为 `1200`。

## 2. 打开示例，先只读取，再自动应用

1. 在 Studio 主窗口点击「项目与流程」，然后点击「打开」。
2. 在解压后的程序目录选择 `platform-project.json`。它和 `AutomationStudio.exe` 在同一目录。
3. 「选择流程」选 `conditional-frequency`。在「本次运行输入（JSON）」中用以下内容替换原有输入。

   ```json
   {"frequency": 1575.42, "applyChanges": false}
   ```

4. 点击「运行流程」。这次只读 **Applied value**。如果刚才手动应用了 `1200`，结果里的 `outputs.actual` 应为 `"1200"`。如果启动后从未应用过，应为 `"1"`。
5. 等上一次任务结束，把「本次运行输入（JSON）」替换为以下内容，再点「运行流程」。

   ```json
   {"frequency": 1575.42, "applyChanges": true}
   ```

6. 观察模拟目标的 **Applied value** 变为 `1575.42`。这个流程先填写 **Parameter**，再操作 **Apply**，最后独立读回 **Applied value**。重复练习时请填写和当前生效值不同的数字。此示例的应用分支要求数字在 `0` 到 `10000` 之间，并且要观察到本次生效值变化。

想看延迟验证，可在模拟目标勾选 **Delay apply**，再以 `1234.56` 和 `true` 运行一次。目标约半秒后更新生效值，流程会等待实际变化。

## 3. 确认任务结果

1. 回到 Studio 主窗口，点击「队列与历史」。
2. 选择刚提交的任务行。右侧查看 `id`、`status`、`business`、`outputs` 和 `actions`。刚提交时可以看到排队或运行状态，等它进入终态再核对。
3. 对照以下预期。`outputs.actual` 是目标读回的文本，所以在 JSON 中带引号。

   | 本次输入 | 任务状态 `status` | 业务状态 `business` | 如何确认 |
   | --- | --- | --- | --- |
   | `applyChanges: false` | `Succeeded` | `NotApplicable` | `outputs.actual` 与窗口里的 **Applied value** 一致。 |
   | `applyChanges: true`，设置新值 | `Succeeded` | `Verified` | `outputs.actual` 和 **Applied value** 均为预期值。向下滚动详情，在 `groupEvidence` 中查看应用前后的证据。 |

如果输入框已更新，但业务状态为 `Unknown` 或验证失败，先看 `code`、`reason` 和 `actions`，再检查 **Applied value**。发现隔离提示时，先通过「查看隔离」核对原任务及外部状态，确认安全后再按界面提示复核。结果未确认时不要重复提交写入。

## 4. 自己找控件、拾取并保存

1. 回到 Studio 主窗口，点「刷新窗口」。在筛选框输入 `AutomationMockTarget`，选择标题为 **Automation Mock Target** 的一行。
2. 展开左侧控件树。选择一个控件，右侧可查看名称、AutomationId、类型、边界及支持的模式。
3. 点击「拾取控件」，把鼠标移到模拟窗口的 **Parameter** 输入框上。看到 Studio 的拾取预览后按 **F8** 确认。按 **Esc** 可退出拾取。练习拾取时无需点击输入框。
4. 点「高亮控件」，观察输入框边界。高亮会自动消失，也可以再点一次关闭。
5. 在「元素名称」填写 `DemoParameter`，点「保存元素」。在「已保存元素」中选中它，点「验证规则」，查看是否能唯一定位。
6. 关闭并重新启动模拟目标。在 Studio 刷新窗口，并选择新的实例，再验证 `DemoParameter`。也可以重新运行第 2 节的示例，检查同一项目能否应用到重启后的目标。

「保存元素」保存的是定位规则。示例项目已经内置 **Parameter**、**Apply** 和 **Applied value** 的规则，因此可以直接运行第 2 节。

## 5. 保存并修改自己的项目副本

1. 在「项目与流程」打开示例，点击「另存」。在文档文件夹中保存为 `mock-training.json`。
2. 在「步骤顺序」选择 `read-twice`（`Repeat`），在「步骤参数、验证、条件、循环或输出（JSON）」把 `"count": 2` 改成 `"count": 3`。保留其他字段。
3. 点「应用编辑」，再点「验证选中步骤」检查配置，然后点「保存」。
4. 将「本次运行输入（JSON）」里的 `applyChanges` 设为 `false`，运行流程。到任务详情的 `actions` 查看三次 `read-applied` 读回记录。
5. 下次点击「打开」，选择自己的 `mock-training.json`，即可继续练习。

## 6. 练习取消与排查问题

1. 等已有任务结束，关闭模拟窗口，保留 Studio。
2. 在「项目与流程」提交一次只读流程。目标缺席时会进入等待状态。示例最多等待 4 秒，点击「运行流程」后紧接着点「取消任务」。
3. 在「队列与历史」核对该任务已取消且没有派发后续目标操作。如果窗口等待先到期，历史会记录窗口未找到。重新打开模拟目标后，可以提交新的只读任务。
4. 练习结束时先查看是否还有排队或运行中的任务，再关闭 Studio 和模拟目标。关闭 Studio 后，Agent 会继续处理已提交的任务。

| 遇到的情况 | 处理方式 |
| --- | --- |
| 文件对话框找不到项目 | 返回解压目录，选择与 `AutomationStudio.exe` 同级的 `platform-project.json`。 |
| 没找到窗口，或窗口引用失效 | 确认模拟目标已打开。刷新窗口并重新选择实例。 |
| 提示目标或元素有歧义 | 只保留一个模拟目标，并确认规则唯一匹配后再执行。 |
| 顶部提示「原请求查无记录 · 请处理」 | 回到 Studio 主窗口，点击底部「放弃等待」并确认。Studio 会再次查询 Agent，把查无记录的旧请求保留备查，然后允许重新运行示例。只有确实想以旧参数执行时，才选择「重发原请求」。 |
| Studio 无法连接 Agent | 确认使用同一个程序包目录和同一个 Windows 用户。若此前运行了其他版本，先确认该版本没有活动任务，再退出旧版 Agent 并重新打开当前 Studio。 |
| 点击运行后没有立即看到新值 | 查任务历史中的状态和错误。已勾选 **Delay apply** 时，等待读回验证完成。 |

## 附录：在 PowerShell 运行同一个只读流程

保持同一程序包的 Studio、Agent 和模拟目标可用。在程序包根目录打开 PowerShell，再运行以下命令。

```powershell
.\AutomationCLI.exe version
$id = "mock-read-$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
'{"frequency":1575.42,"applyChanges":false}' | .\AutomationCLI.exe submit .\platform-project.json conditional-frequency - $id --wait 15000
.\AutomationCLI.exe query $id
```

`--wait 15000` 限制客户端等待时间。若 CLI 返回 `ClientWaitTimedOut`，用原 ID 执行 `query` 查看结果，Agent 仍可能在处理该任务。
