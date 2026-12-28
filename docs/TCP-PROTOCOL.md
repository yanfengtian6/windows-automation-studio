# S3 回环 TCP 协议

Agent 默认仅提供已认证的本地 Named Pipe。使用 `--tcp-port <端口> --catalog <本地目录文件>` 显式启用 IPv4 的 `127.0.0.1` 监听。端口 0 由系统分配。目录文件是 UTF-8 JSON，根字段为 `v: 1` 与 `projects`。每个项目 ID 映射到 `project` 快照及 `flows` 白名单。TCP 参数只引用已注册 ID。

## 认证与消息

所有 TCP 帧均使用四字节网络序长度和 UTF-8 JSON，单帧最多 65,536 字节。客户端通过本地 Named Pipe 请求 `tcp-ticket`。Agent 先校验 Windows 用户、登录会话及完整性级别，再发放有效期八秒、只能使用一次的随机密钥和票据 ID。

1. 客户端发送 `{v:1,ticket:<ID>}`。Agent 返回随机 `nonce` 及服务端 `proof`。客户端验证服务端证明后发送请求。
2. 请求帧包含 `v:1`、从零递增的 `sequence`、版本化 `request` 和 `proof`。应答帧包含相同序号、`response` 和应答证明。
3. `proof` 是原生 CNG HMAC-SHA-256 的小写十六进制结果。消息由角色、随机数、十进制序号及紧凑规范 JSON 文档组成，前三项后各含一个 LF。角色为 `server`、`request` 或 `response`。服务端挑战使用序号 -1 和空文档。规范 JSON 使用项目 JSON 序列化器按键名排序及其数字格式，客户端可使用 `AutomationCLI --tcp`。
4. TCP 帧承载票据 ID 与证明。票据密钥经受 Windows 访问控制的管道发放。每次连接有 2.3 秒整体预算，最多处理四条请求。监听一次处理一个连接，等待队列最多八个，并限制发放票据数量及接受频率。

## 能力

| 操作 | 参数 |
|---|---|
| Ping、GetVersion | 空对象 |
| SubmitTask | id、project、flow、inputs |
| QueryTask、CancelTask、GetTaskResult | id |
| ListTasks | cursor、limit |

提交进入与 Studio 和本地 CLI 相同的 Agent FIFO。连接关闭后，使用新票据和原请求 ID 查询。需要继续确认受理时，复用原请求 ID 和内容。只允许查询与控制目录授权范围内的任务，历史分页也按该范围过滤。隔离解除保留在本地受控入口。

本版本通过回环连接验证认证和消息完整性。局域网监听保持关闭，启用条件为独立完成加密传输和身份认证验收。Windows 7 实机状态另见阶段报告。[Windows CNG](https://learn.microsoft.com/en-us/windows/win32/seccng) · [Windows Winsock2 选项](https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-setsockopt)
