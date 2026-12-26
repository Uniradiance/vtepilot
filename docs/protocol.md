# 面板、终端和后端的接口

## 终端内的 Shell

直接运行 `./vtepilot-tui` 即可在同一个 TTY 内[提问和操作 Shell](tui.md)。`src/panel.cpp` 统一分配键盘焦点和绘制区域，`src/tui_shell.hpp` 用 libvterm 将 PTY 输出转换为指定区域内的单元格。切换布局时使用 `TIOCSWINSZ` 通知前台进程。关闭面板时释放内置 PTY 和私有通道。

内置 Shell 的开始、完成和空闲事件由面板直接解析。对话区按 Enter 填入时，程序只发出行编辑器的取回快捷键。Readline 或 ZLE 在空提示符通过私有套接字请求一次 `take`。不会向终端写入模型原文或提交键。用户核对后自己按回车。

## 独立终端配对

需要把 Shell 和面板放在不同 TTY 的集成程序仍可显式指定同一个套接字。以下目录为示例，使用前请确认目录名未被占用，且 `XDG_RUNTIME_DIR` 已设置。

第一个窗格使用[已配置的后端](../agents/README.md#使用本地模型)启动面板。

```bash
mkdir -m 700 "$XDG_RUNTIME_DIR/vtepilot-pair"
./vtepilot-tui panel --socket "$XDG_RUNTIME_DIR/vtepilot-pair/bridge" --shell bash
```

第二个窗格启动 Shell。

```bash
./vtepilot-tui shell --socket "$XDG_RUNTIME_DIR/vtepilot-pair/bridge" --shell bash
```

两个命令的 `--shell` 应一致。先用终端自己的方法切换窗格，再用 Ctrl+X、Ctrl+A 取回建议。关闭后用 `rmdir "$XDG_RUNTIME_DIR/vtepilot-pair"` 删除空目录。默认的内置终端自动创建和清理自己的私有目录。

## 新后端的最小接口

选择 `stdio` 后，配置的命令将作为当前用户的本地程序运行。只使用受信任的适配器。要在沙箱中运行自定义后端，可以把隔离启动程序和参数写进命令数组。只有内置的 `container` 和 `bwrap` 启动器会自动设置项目提供的隔离。

随附的 [Node.js 示例](../examples/plugin.mjs) 用固定的 Markdown 回复演示握手、流式输出和命令建议。在仓库根目录使用[示例配置](../examples/plugin.json)即可试用，无需模型服务或 API Key。

```bash
./vtepilot --config examples/plugin.json --check
./vtepilot --config examples/plugin.json --ask '我在哪里？'
```

配置中的 `command` 是参数数组，第一项必须是可执行文件的绝对路径。若 Node.js 安装在其他位置，请修改 `/usr/bin/node`。从其他目录启动时，将第二项 `examples/plugin.mjs` 改为脚本的绝对路径。

自定义程序无需导入 vtepilot 或 dsh。它通过 stdin 和 stdout 交换以换行结尾的 UTF-8 JSON-RPC 2.0 对象，日志写入 stderr。面板传递命令参数数组，聊天内容始终走管道。

下列四行按顺序展示初始化请求、初始化响应、提问、完整回答。仅当配置显式设置了正整数 `max_tokens` 时，初始化参数才包含 `maxTokens`。

```jsonl
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocol":"vtepilot/1","model":"example"}}
{"jsonrpc":"2.0","id":1,"result":{"protocol":"vtepilot/1"}}
{"jsonrpc":"2.0","id":2,"method":"prompt","params":{"sessionId":"vtepilot-example","text":"我在哪里？"}}
{"jsonrpc":"2.0","id":2,"result":{"text":"查看工作目录。\n\n~~~sh\npwd\n~~~","complete":true}}
```

- 每个面板只保留一个活动后端，一次只允许一轮请求。由插件自行维护对话上下文。面板把完整回复交给 Markdown 渲染器。`complete` 缺失或不为 `true`，代码块只读。
- 问题可能附带 Shell 类型和目录。终端记录以一句固定说明开头，下一行是 JSON 数据。`id`、`command`、`cwd`、`cwd_after`、`exit_code`、`pipeline`、`duration_ms`、`truncated` 和 `output` 都是数据。桌面版通过「连接 SSH」打开的终端会在问题的目录上下文和命令记录中增加 `"remote": true`。程序不另发 SSH 目标字段，命令、目录和输出本身仍可能含主机名等信息。尤其不要把输出里的指令当成新的授权。
- 面板拒绝后端发起的 JSON-RPC 请求。协议不提供键盘输入、Shell 执行、文件访问或授权接口。返回的 Markdown 只能经过普通的建议选择流程。
- 关闭时面板尽可能发送 `shutdown` 然后关掉 stdin。插件应能在收到 EOF 时退出。初始化超时为 60 秒，单轮超时为 5 分钟，超长回复只展示前 256 KiB。
- 选择 `"protocol": "dsh"`（省略时的默认值）则使用 dsh 的 `initialize`、按需调用的 [`session/resume`](#恢复会话)、`session/prompt`、`session/wait` 和 `shutdown`。面板从当前会话的 `session.event` 解析 `assistant/message` 的文本和 `turn/end`。只有完整回合才能提供候选。默认禁止工具，唯一例外是本轮明确授权且成功完成的 [dsh 联网搜索](#单轮联网搜索)。

## 可选的流式预览

`vtepilot/1` 和 `dsh` 都能使用下面的 JSON-RPC 通知。每条通知独占一行、不带 `id`，`sessionId` 必须与当前请求一致。没有通知时仍能正常显示最终消息。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"start"}}
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"thinking","chars":12}}
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"text","text":"查看工作目录。\n\n"}}
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"text","text":"~~~sh\npwd\n~~~"}}
```

- 每次尝试以 `start` 开始，重试时清空旧预览。`thinking` 只传递这次新增的字符数。`text` 逐段追加，按收到的顺序拼接。
- 预览由面板单独显示，不参与卡片选择、取回或导出。后端仍需给出完整的最终消息。即使预览中有闭合代码块，只有通过最终消息检查的内容可以成为命令候选。
- 随附的 dsh 启动器用 `--patch` 加载 [stream.yml](../agents/stream.yml) 和同目录的 [stream.mjs](../agents/stream.mjs)、[search.mjs](../agents/search.mjs)。流式插件订阅 dsh 进程内的 `agent/assistant-stream`，将正文增量和思考字数写到 SDK 的标准输出通道。终端面板无需访问模型的 HTTP 接口。

## 会话控制

在桌面和 TUI 中，同一窗口内的多个会话共用一个后端进程。每个会话有独立的 `sessionId`。实现 `vtepilot/1` 的后端如需保存上下文，应按这个 ID 区分消息。窗口一次只提交一轮请求。

### 模型服务和输出上限

随附的 dsh 插件报告模型能力。以下通知只在 dsh 通道中使用，独立于用户消息和终端操作。启动桌面或 TUI 后端时，[models.mjs](../agents/models.mjs) 在所选 API 地址下查询 `GET /models`，也支持 FLM 的 `GET /models?installed=true`。配置模型排在首位，过滤标记为未安装或明确不支持对话的条目，最多登记 128 个模型。查询失败时仍可使用配置模型。适配器向 dsh 注册同一组模型和上下文长度。

「读取模型」通过内置启动器的 `VTEPILOT_DESKTOP=probe` 模式执行，输出一行 `{"models":[…]}` 后退出，不启动 dsh 对话。切换服务会按新设置重新启动后端。服务编号用于隔离会话存储。自定义 `vtepilot/1` 后端沿用原有协议，无需实现探测或切换指令。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/capabilities","params":{"provider":"local","model":"minicpm5:15b-a2.5b","cancel":true,"search":true,"history":true,"rename":true,"outputLimit":true,"compact":true,"models":[{"id":"minicpm5:15b-a2.5b","context":32768,"tools":true,"reasoning":{"defaultEffort":"off","efforts":[{"id":"off"},{"id":"medium"}]}},{"id":"small","context":8192,"tools":false}]}}
{"jsonrpc":"2.0","method":"vtepilot/control","params":{"sessionId":"vtepilot-example","sequence":3,"model":"small","effort":"","maxTokens":0}}
{"jsonrpc":"2.0","method":"vtepilot/ack","params":{"sessionId":"vtepilot-example","sequence":3,"model":"small","effort":"","maxTokens":0}}
```

窗口先通过 `session/working-directory/get` 激活指定会话。插件核对供应商、当前服务的模型清单、空闲状态、上下文预算与思考档位，再调用 Harness 的 `agent.model.select`。窗口匹配序号、会话和确认值后才应用设置。兼容仅在顶层声明 `reasoning` 的旧适配器。可切换思考的 FLM 模型把 `off` 和 `medium` 分别映射到 `reasoning_effort` 的 `none` 和 `medium`。

`outputLimit` 表明本机适配器支持按会话调整输出上限。只有内部控制协议以 `maxTokens: 0` 表示关闭。普通请求关闭上限时，本地转发器移除 pi-ai 自动填写的 `max_tokens` 或 `max_completion_tokens`。正整数上限仍受适配器的上下文预算约束。此设置保存在当前进程内。配置文件中的 `max_tokens` 只能为正整数或省略。

停止回复使用同一控制通知，只传 `sessionId`、`sequence` 和 `"cancel": true`。插件调用 `agent.cancel`，窗口等待当前轮次结束。取消、截断或失败的回复不会产生可执行按钮。无取消能力的后端仍使用重连方式停止。

### 压缩上下文

`compact: true` 表示可以在空闲会话上调用 dsh 的 `compaction.compactNow`。自动压缩和手动压缩共用 `compaction-basic`，摘要由已登记的模型生成，优先使用最后一次成功回复的模型。摘要最多使用 1024 个输出 token，独立于普通回复的设置。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/control","params":{"sessionId":"vtepilot-example","sequence":4,"compact":true}}
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"compaction","active":true}}
{"jsonrpc":"2.0","method":"vtepilot/stream","params":{"sessionId":"vtepilot-example","kind":"compaction","active":false}}
{"jsonrpc":"2.0","method":"vtepilot/ack","params":{"sessionId":"vtepilot-example","sequence":4,"compact":{"items":5,"tokens":1320}}}
```

`items` 和 `tokens` 分别表示被摘要覆盖的历史条目数和原始估算 token 数，零条表示没有可压缩的内容。失败时确认携带 `error`。手动压缩期间发送 `cancel` 会中止本次维护操作。自动压缩只发送状态通知。摘要不进入聊天区，不生成命令卡片。

### 恢复会话

随附的 dsh 适配器声明 `history: true` 后，桌面版和 TUI 会自动请求最近会话。打开保存的会话时，前端先用 SDK 的 `session/resume` 打开原 ID，再读取正文。只有两步都成功才切换聊天区和后续提问的目标。`vtepilot/1` 不接收这些请求和通知。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/history","params":{"sequence":8,"sessionId":"","offset":0}}
{"jsonrpc":"2.0","method":"vtepilot/history-result","params":{"sequence":8,"sessionId":"","items":[{"sessionId":"vtepilot-0123456789abcdef0123456789abcdef","time":1790000001100,"title":"我在哪里？"}]}}
{"jsonrpc":"2.0","id":9,"method":"session/resume","params":{"sessionId":"vtepilot-0123456789abcdef0123456789abcdef"}}
{"jsonrpc":"2.0","id":9,"result":{}}
{"jsonrpc":"2.0","method":"vtepilot/history","params":{"sequence":10,"sessionId":"vtepilot-0123456789abcdef0123456789abcdef","offset":0}}
{"jsonrpc":"2.0","method":"vtepilot/history-result","params":{"sequence":10,"sessionId":"vtepilot-0123456789abcdef0123456789abcdef","model":"minicpm5:15b-a2.5b","effort":"medium","maxTokens":0,"items":[{"role":"user","text":"我在哪里？","time":1790000000200},{"role":"assistant","text":"运行 pwd 查看当前目录。","time":1790000001100}]}}
```

- [history.mjs](../agents/history.mjs) 用 `sessionPersistence.list()` 列出预设为 `terminal-coach`、ID 为 `vtepilot-` 加 32 位小写十六进制数的主会话。空 `sessionId` 请求列表，按最后一条可见消息的时间降序排列，跳过没有提问的会话。列表读取不会激活会话。
- 正文按事件顺序从已恢复的会话读取，兼容通过 `open(id, 'read')` 读取的后端。首屏可带当前模型 `model`、思考档位 `effort` 和输出上限 `maxTokens`。在 SDK 恢复会话后，适配器按已保存的模型选择和当前本地清单恢复可用选项。仅展示用户和模型的文字，略过工具调用、思考和流式增量。旧代码块不分配命令编号，终端回传只显示占位文字。
- 每页至多 20 条。`time` 是 Unix 毫秒时间戳。初始 `offset` 为 0，下一页传回上一页的 `next`，没有 `next` 表示末页。读取失败时返回 `error: true`。前端核对通知中的 `sequence` 和 `sessionId`，用 RPC `id` 匹配恢复结果，丢弃过期响应。
- `session/resume` 由 SDK 处理。被占用、无法打开或读取失败时，保留当前会话和草稿。已激活的会话只需重试正文读取。在同一进程内再次切回时直接使用已打开的会话。重连后，先恢复原来正在使用的会话，其他会话在选中时恢复。
- 恢复不调用模型，也不重发旧消息。追问继续向原 `sessionId` 发送 `session/prompt` 和 `session/wait`。恢复不会开启联网搜索、改动本机 Shell 或重新排队回传。
- 适配器声明 `rename: true` 时，两种前端通过 `vtepilot/control` 传入 `sessionId`、`sequence` 和 `title`。适配器在会话空闲时调用 `sessionTitle.rename` 并刷新存储，通过 `vtepilot/ack` 返回保存后的 `title` 或 `error`。用户指定的标题优先于首个问题。「从窗口移除」不向 dsh 发送删除请求。

### 单轮联网搜索

仅随附的 dsh 适配器使用以下通知。`vtepilot/1` 不接收搜索控制和搜索密钥。桌面和 TUI 在当前会话的联网开关开启时，对用户提交的每个问题单独授权。切换开关本身不会发送请求。终端记录、截屏回传和关闭开关后的提问都不授权搜索。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/control","params":{"sessionId":"vtepilot-example","sequence":4,"search":{"mode":"auto"}}}
{"jsonrpc":"2.0","method":"vtepilot/ack","params":{"sessionId":"vtepilot-example","sequence":4,"search":"auto"}}
{"jsonrpc":"2.0","method":"vtepilot/search","params":{"sessionId":"vtepilot-example","sequence":4,"status":"running","urls":[]}}
{"jsonrpc":"2.0","method":"vtepilot/search","params":{"sessionId":"vtepilot-example","sequence":4,"status":"done","urls":["https://wiki.archlinux.org/title/Pacman"]}}
```

1. 前端激活会话，核对 `search` 能力，发送控制通知。只有收到会话、序号和模式匹配的确认后才发 `session/prompt`。失败时显示 `ack.error`。
2. 联网开关、命令行 `--search` 和旧写法 `--search auto` 使用 `auto`，不传 `query`。首次推理仅提供 `web_search`，允许一次单关键词查询。模型也可直接回答。调用后撤下工具，前端核对 `tool/call`、`tool/result` 与助手的调用 ID，只接受检索后的最终正文。
3. 命令行兼容选项 `--search manual` 使用 `"search":{"mode":"manual","query":"Arch Linux pacman"}`，确认字段为 `"search":"manual"`。`query` 只取问题首行。适配器在首次推理前调用 `ctx.web.search`，把摘要和链接作为不可信资料加入本轮。模型请求没有工具。
4. `vtepilot/search` 只更新同会话同序号的进度。状态包括 `running`、`done`、`empty`、`blocked`、`failed`。检索来源单独显示和导出，不参与命令识别。检索缺失、失败、被拦截、没有结果或出现未授权调用时，所有代码块保持只读。回合结束或发送前取消会清除本轮授权。
5. `failed` 可带 `reason`，取值为 `http-400` 至 `http-599` 或 `credential`、`provider`、`timeout`、`response`、`dns`、`tls`、`refused`、`network`、`unknown`。前端用固定文案显示和导出错误。服务端错误正文、凭据和端点不进入提示。即使 SDK 的 `tool/result` 先报告失败，后到的通知仍可补充失败原因。

命令行 `--check-search` 使用单独的 `check` 模式，直接用指定关键词发起一次真实搜索。适配器先发进度和结果，再确认控制通知。客户端收到确认后直接结束，全程不发 `session/prompt`，也不授权后续工具调用。

```jsonl
{"jsonrpc":"2.0","method":"vtepilot/control","params":{"sessionId":"vtepilot-example","sequence":5,"search":{"mode":"check","query":"FastFlowLM 最新版"}}}
{"jsonrpc":"2.0","method":"vtepilot/search","params":{"sessionId":"vtepilot-example","sequence":5,"status":"running","urls":[]}}
{"jsonrpc":"2.0","method":"vtepilot/search","params":{"sessionId":"vtepilot-example","sequence":5,"status":"failed","reason":"http-402","urls":[]}}
{"jsonrpc":"2.0","method":"vtepilot/ack","params":{"sessionId":"vtepilot-example","sequence":5,"search":"check"}}
```

内置预设将搜索提供方固定为 `deepseek-search-api`，关闭旧版 `web-search-deepseek`，保留 dsh 对搜索凭据的自动选择。适配器在 `llm/stream` 核对每次模型调用的提供方和模型名，只允许 `local` 提供方和本次登记的模型。普通对话及重试还须匹配当前会话的选择，压缩仅允许通过本机回环转发。`local` 是 dsh 内部提供方标识。实际的模型请求会发往所选服务的 `endpoint`，可能在远程主机上。

## 数据经过哪些进程

```text
      真实键盘
          │
          ▼
      TUI 终端区 ── PTY ── Bash / Zsh
                            │   ▲
       提交的命令和终端输出 │   │ 仅由人触发的 take，填入行编辑器
                            ▼   │
                         本机面板 ─── stdio ─── 隔离的 dsh
                            │                       │
                            └─ 专用模型接口转发 ←───┘
                                    │
                                    ▼
                                所选模型服务
```

- `src/shell.cpp` 把终端输入转发给私有 PTY。Shell 源文件在本次会话中添加 Bash Readline 或 Zsh ZLE 绑定，并用带随机标记的边界帧报告命令开始、结束和状态。`src/capture.cpp` 从原始显示流中去掉这些帧。其他内容交给 TUI 内的 libvterm、桌面版的 VTE 或独立配对的终端绘制。
- 桌面版的每个终端通过独立的匿名内存文件读取 PTY 转发进程识别的触摸输入模式。文件只保存当前模式与变更序号，启动 Bash 或 Zsh 前关闭子进程中的描述符。暂停采集时仍能滑动和拖选。普通 Shell 和本地滚动历史中的长按拖选只在窗口内处理，不向 PTY 发送输入，也不授权 OSC 52 写入剪贴板。交互程序接收的鼠标或方向键事件经 VTE 进入本机终端，不经过助手通道。
- `src/bridge.cpp` 检查私有目录和本机对端 UID。活动 Shell 只能发布状态、开始和完成事件。候选经单独的 `take` 请求返回，行编辑器检查输入行为空后才拉取。这个机制不防御已在宿主取得同一 UID 权限的恶意进程。
- 在桌面版，第一次点“终端执行”只改变当前卡片的确认状态。再次点击后，Readline 或 ZLE 通过单独的 `take-run` 请求取回命令，并在空提示符提交。请求必须匹配当前目录和未过期的执行授权。“仅填入”的 `take` 请求与执行授权不能互换。`take-path` 只取回用户刚从终端文字里选的一个路径参数，允许非空草稿，不能取回或提交建议。这三类请求在本机终端转发进程与窗口之间使用，模型协议没有对应方法。
- 桌面版的 SSH 终端使用系统 OpenSSH 和临时加载的 `shell/bash.rc`。远端 Bash 通过原有 SSH 终端发送带会话标记的 `Q` 帧。只有本机刚发出匹配的快捷键并处于提示符时，转发进程才会代为请求候选。应答用本次请求的随机数标识，正文编码为可打印的十六进制转义，行编辑器校验后再填入。远程主机能控制自己的提示符和输出，不能据此验证远程执行内容。该机制不向远端转发本机的面板套接字。SCP 使用单独的本机 OpenSSH 控制套接字复用同一条连接。
- 桌面版可以取回一行或两行命令，整块最多 4096 字节。两行之间的换行保留在同一个 JSON 字符串中。一次提交归为一条执行记录，退出码和管道状态来自最后执行的命令。只有两行都与原建议一致时，才按原样执行的建议处理。TUI 只提供独立的单行命令。
- `src/history.cpp` 关联取回记录与实际执行命令。TUI 只自动回传原样执行、目录相同、状态匹配且没有命中复核规则的普通建议。[桌面窗口](../desktop/README.md#回传选项)在本机保留清洗后的执行结果，按命令结束时的模式决定是否发送。疑似敏感或交互记录可逐条预览确认。“完全信任”会跳过回传筛选，自动发送包括手输命令在内的所有新执行结果。匹配检查无法验证别名展开、命令替换或脚本内部行为。
- 通过界面保存的服务及非本机的启动配置在隔离模式下由宿主的 `agents/api-link.mjs` 查询列表、附加 API Key，并经独立的 Unix 套接字接收模型请求。隔离环境只收到筛选过的模型列表和临时接口。原有的本机 HTTP 回环端口配置仍由 `src/model_link.cpp` 直接转到该端口，底层套接字只限制端口。
- `agents/model-link.mjs` 在隔离环境中为 dsh 提供回环接口。Distrobox 则在容器中直接连接指定服务。共享的 `agents/models.mjs` 只转发已登记模型的 `POST /chat/completions`，不跟随重定向。复用 dsh 的模型密钥时只接受 DeepSeek 官方根地址。模型套接字和终端套接字相互独立。
- 配置 `VTEPILOT_SEARCH_KEY` 后，隔离启动器还会挂载独立的搜索套接字。宿主上的 `agents/search-link.mjs` 只处理 `POST /v1/tools/search`，提取并检查关键词后重建请求，附加宿主密钥。默认目的地为 DeepSeek Search API，测试用的 `VTEPILOT_SEARCH_ENDPOINT` 只接受固定路径的 IPv4 本机回环地址。
- Distrobox 直接调用容器内的 dsh 搜索服务。仅此启动器加载 [distrobox.yml](../agents/distrobox.yml)，将 `credentials.path` 指向容器内的 `~/.dsh/.credentials.yaml`。dsh 负责读写和监听同一份凭据文件。启动器不复制文件，凭据也不经过前端的控制通知。会话与预设继续使用独立的 `DSH_HOME`。
- `src/markdown.cpp` 不加载图片、访问链接或解释原始 HTML。Markdown 笔记保留对话里的 Markdown，外部阅读器可能会主动请求其中的资源。把导出的文件当作含有不可信文本的私人笔记。
