# 模型服务与后端配置

桌面版和 TUI 共用模型服务。下文的命令都从[仓库根目录](../README.md#编译和安装)运行。使用 TUI 时，把命令中的 `./vtepilot` 换成 `./vtepilot-tui`。

[配置模板](../examples/README.md) · [添加服务](#模型服务与快速切换) · [准备本地模型](#使用本地模型) · [选择后端](#2-选择后端) · [配置文件](#3-可选的启动配置) · [联网搜索](#联网搜索)

## 模型服务与快速切换

1. 桌面版按 **Ctrl+,**，或点齿轮 →「模型服务设置」→「添加服务」。可选 [Unsloth Studio](https://github.com/unslothai/unsloth/blob/main/unsloth_cli/commands/studio.py)、FLM、[DeepSeek](https://api-docs.deepseek.com/zh-cn/) 或自定义。使用 llama.cpp 或 Ollama 时选「自定义」，也可以直接使用[对应的文件模板](../examples/README.md)。
2. 填写服务名称和 OpenAI 兼容的 Chat Completions 流式接口。可以填 API 根地址，也可以粘贴完整的 `…/chat/completions` 地址。远程服务请用 HTTPS。选好认证方式后，点「读取模型」选择默认模型，或手动填模型 ID。读取列表只请求模型信息，不发送问题。
3. 展开「dsh 运行环境」选择[已准备好的启动方式](#2-选择后端)，然后点「保存并使用」。默认沿用当前运行环境。没有启动配置时，首次添加会优先选择源码目录旁已构建的 dsh 和 Bubblewrap，否则使用 Docker。隔离模式下保存的服务需要宿主机有兼容 dsh 的 Node.js。使用 Distrobox 时，地址和 Harness 路径以容器内为准。
4. 以后点输入框下的服务名或按 **Ctrl+M** 即可[切换服务和模型](../desktop/README.md#快速切换服务)。**Ctrl+1 到 Ctrl+9** 直达对应服务，**Ctrl+0** 回到启动配置。若 FLM 启动失败，直接切到已保存的 Unsloth 即可。服务故障不会自动把问题转发到外部 API。

在 TUI 对话区按 **F7** 后用数字切换，也可用方向键选择并回车。**U**、**F**、**D** 分别添加 Unsloth、FLM、DeepSeek，**N** 新增自定义服务，**E** 编辑，按两次 **Delete** 移除。编辑时用 Tab 换项，左右键选择选项，Ctrl+U 清空，Ctrl+S 保存并使用，Esc 取消。

切换保留当前窗口内的聊天记录、草稿和 Shell。不同服务各用自己的模型上下文。若想交给另一个模型继续解答，先勾选「将最近问答引用到草稿」（在 TUI 的 F7 菜单按 Tab），检查后再发送。新保存的服务默认手动回传终端结果。远程调用可能产生费用，提问时也请留意随消息附带的工作目录。

### API Key 和设置保存

- 无需认证的本机服务可选「无需密钥」。也可使用环境变量 `VTEPILOT_MODEL_KEY`，或为每个服务单独填写 Key。
- 选择「复用 dsh 的 API Key」只允许访问 `https://api.deepseek.com`。隔离模式从宿主机的 `$DSH_HOME`（默认 `~/.dsh`）读取 dsh 保存的 DeepSeek API Key，也可使用 `DEEPSEEK_API_KEY` 或 dsh 的 `.env`。Distrobox 从容器内读取。只有 dsh 账号登录凭据时，请另填 API Key。[联网搜索凭据](#搜索凭据)单独处理。
- 桌面、TUI 和命令行共用 `$XDG_CONFIG_HOME/vtepilot/services.json`（默认 `~/.config/vtepilot/services.json`）。按启动配置的绝对路径分别记住服务列表和选择，不改原配置。手动填写的 Key 以**明文**保存，文件权限为 `0600`。使用环境变量或复用 dsh 时只保存来源。修改服务地址后需重新输入手填的 Key。

## 使用本地模型

内置助手使用 [DeepSeek Harness](https://github.com/deepseek-ai/deepseek-harness) 的 `sdk-preset`。在 [agents/coach.yml](coach.yml) 中注册的 `terminal-coach` 不提供系统工具。以下介绍如何准备模型和运行环境。日常使用可直接在界面中设置，示例配置和命令行参数也继续可用。

### 1. 启动模型服务

使用提供 OpenAI 兼容 `/v1/chat/completions` 流式接口的本机服务。已有服务可直接在「模型服务设置」中填写地址和模型名。例如使用 llama.cpp 时，将下面路径替换为自己的 GGUF 文件。

```bash
llama-server -m /path/to/model.gguf --alias local --host 127.0.0.1 --port 8080 -c 16384 --temp 0.2
```

`model` 要与服务注册的模型名一致。`context` 要与服务实际分配给单个会话的上下文一致。此处配套的 dsh 适配层会额外预留 4096 个 token，建议先使用 16384。若服务需要密钥，在启动程序前将 `VTEPILOT_MODEL_KEY` 放入环境，避免把密钥写入配置或聊天。

### 2. 选择后端

**Docker 或 Podman** 可以使用随附的 [Containerfile](Containerfile)。模型服务模板默认使用下方的本机镜像。首次使用 Docker 时，在仓库根目录运行以下命令。

```bash
docker build -t localhost/vtepilot-dsh:local -f agents/Containerfile agents
```

按[模板说明](../examples/README.md)选择模型服务。下面的命令假设已将本地服务的地址和模型 ID 填入 `config.local.json`。若已有其他镜像，请在配置中指定 `image`，并确认镜像提供 `node`、`dsh` 和兼容的 SDK 预设。

```bash
./vtepilot --config config.local.json --check
./vtepilot --config config.local.json --ask '怎样确认内核版本？'
./vtepilot --config config.local.json
```

Podman 用户将构建命令中的 `docker` 换成 `podman`，并把配置里的 `engine` 改为 `podman`。运行时使用本机镜像，不自动拉取。镜像示例固定 dsh `0.3.0-alpha.1`，构建时需要访问镜像仓库和 npm。运行中的后端禁用外部网络，通过宿主机访问选定的模型服务。

**Bubblewrap** 适合本机已构建 dsh 的环境。需要宿主上有 `bubblewrap`、兼容该 dsh 的 Node.js，以及可用的非特权用户命名空间。将 [Bubblewrap 模板](../examples/bwrap.json) 复制到 `config.bwrap.json`，填写 `endpoint`、`model` 和 `harness`。Harness 目录中应有 `apps/cli/lib/bin.js` 和已安装的依赖。

若希望从源码目录自动查找 dsh，请删除副本中的整个 `harness` 字段。程序依次查找 `../deepseek-harness` 和 `../harness/deepseek-harness`。

```bash
./vtepilot --config config.bwrap.json --check
./vtepilot --config config.bwrap.json
```

**Distrobox** 可以复用已有容器。将 [Distrobox 模板](../examples/distrobox.json) 复制到 `config.distrobox.json`。把 `command` 数组最后一项填成容器名，`harness` 填容器内的项目绝对路径。按容器内的网络环境填写 `endpoint` 和 `model`。启动器在容器中运行 `pnpm --silent run dsh --profile sdk-preset`。

```bash
./vtepilot --config config.distrobox.json --check
./vtepilot --config config.distrobox.json
```

[启动脚本](distrobox) 将助手预设、流式与搜索模块和 [Distrobox 凭据配置](distrobox.yml) 传入容器的专用临时目录，退出时清理。容器无需访问宿主机项目目录。vtepilot 与容器内的普通 dsh 共用[登录凭据](#搜索凭据)，会话和预设仍独立保存在 `~/.local/share/vtepilot/dsh-容器名`。该方案沿用已有 Distrobox 的目录共享、网络和用户权限。

`--check` 检查后端握手，不请求模型。`--ask` 会实际发出问题，在交互终端逐段显示正文。重定向或使用管道时，标准输出写入最终正文和本轮检索来源，错误写入标准错误。没有配置文件和已选服务时，程序默认选择 Docker 和上面的本地镜像。自定义后端可使用[独立插件协议](../docs/protocol.md)。

### 3. 可选的启动配置

配置按 `--config FILE`、`VTEPILOT_CONFIG`、`$XDG_CONFIG_HOME/vtepilot/config.json` 的顺序查找。未设置 XDG 路径时使用 `~/.config/vtepilot/config.json`。可从[模板列表](../examples/README.md)选择合适的配置，复制后填完所有空字符串。只加载自己信任的配置，其中的自定义程序会按本机权限启动。

| 配置项 | 含义 |
| --- | --- |
| `backend` | `container`、`bwrap` 或 `stdio` |
| `engine`、`image` | Docker 或 Podman 的命令名和本机镜像名 |
| `harness` | Bubblewrap 使用的已构建 dsh 根目录，或 Distrobox 容器内的 dsh 源码目录 |
| `endpoint` | 支持 HTTP 或 HTTPS 的 OpenAI 兼容 API 地址，默认 `http://127.0.0.1:8080/v1` |
| `model` | 模型服务识别的名称，默认 `local` |
| `context` | 上下文大小，默认 16384。桌面版优先使用 FLM 为各模型报告的 `context_length` |
| `max_tokens` | 可选的单次输出上限，填正整数。默认省略，可在桌面版的会话设置或 TUI 的 Ctrl+P 菜单中临时开启 |
| `output_bytes` | 每次发送的输出正文上限，默认 10000 字节，可设 256 到 65536。另有命令、路径和状态等字段 |
| `auto_send` | `true` 时桌面版自动回传原样执行的建议，包含带风险提示的命令。TUI 只自动回传普通建议。`false` 时两者均需手动预览 |
| `persist_sessions` | 桌面版和 TUI 的 Bubblewrap、Docker 和 Podman 后端默认设为 `true`，由 dsh 在[专用目录](../desktop/README.md#恢复会话)保存会话。设为 `false` 可改用临时目录。Distrobox 等 `stdio` 后端自行管理存储 |

## 联网搜索

桌面版点[**联网搜索**](../desktop/README.md#联网搜索)，或在 TUI 对话区按 **F6**，然后直接问“帮我查一下，Arch Linux 最近对 pacman 有哪些更新？”也可以接着问“升级前要注意什么？”模型会结合对话按需搜索。再次点击或按 F6 即可关闭。新会话和重连后默认关闭。

回答下方的**检索来源**列出本轮查到的链接。终端记录和截屏回传不会触发搜索。模型生成的搜索词会发给 DeepSeek，可能含有对话中的私人信息，也可能产生费用。处理敏感内容前请关闭联网搜索。

命令行提问加上 `--search` 即可。省略时关闭搜索。以下示例使用当前选中的服务，也可以用 `--config` 指定已填写的配置文件。

```bash
./vtepilot --search --ask '帮我查一下，Arch Linux 最近对 pacman 有哪些更新？'
```

开关需要随附的 dsh 预设和支持 OpenAI 格式工具调用的模型服务。`vtepilot/1` 插件没有这个开关。

### 搜索凭据

- **Distrobox** 在所选容器里登录过 dsh 或通过 dsh 保存过 API Key，就可以直接使用。无需另配密钥或运行 Web 服务。vtepilot 和容器里的 dsh 共享凭据，退出登录或更改密钥会同时影响两边。
- **Bubblewrap、Docker 或 Podman** 在启动 vtepilot 的宿主环境中设置 `VTEPILOT_SEARCH_KEY`，宿主需有 Node.js。启用后由宿主转发搜索，密钥保留在宿主。隔离环境仍然禁用外网。未设置时不创建搜索通道，普通对话照常使用。

<details>
<summary>凭据选择、数据范围和旧版命令行用法</summary>

Distrobox 共用容器内的 `~/.dsh/.credentials.yaml`。dsh 优先使用可用的 DeepSeek API Key，否则使用已登录账号。`~/.local/share/vtepilot/dsh-容器名/.env` 里的 `DEEPSEEK_API_KEY` 仍可作为密钥后备。若普通 dsh 使用自定义凭据路径，请相应调整 [distrobox.yml](distrobox.yml)。

正常回答及长对话摘要都使用当前模型服务及其认证方式。模型服务失败时直接报错。搜索只走 DeepSeek Search API 的 `/v1/tools/search`，已禁用调用 DeepSeek 模型的旧版 Messages 搜索。模型没有命令、文件或网页抓取工具。

每次提问最多查询一次，返回至多 3 条摘要。搜索请求不另附原问题或目录。程序会阻止超过 200 字、含路径分隔符、邮箱符号或部分密钥特征的查询，筛选可能漏判或误判。检索失败或无结果时，代码块仅供阅读。

旧脚本的 `--search auto` 与 `--search` 等效。模型服务不支持工具调用时，可用 `--search manual --ask 'Arch Linux pacman 发行说明'`，由 dsh 先查问题首行，再将检索摘要和完整问题交给模型。只有这个命令行选项会直接发送问题首行。

</details>

### 单独检查搜索

普通 dsh 的 `model listing … loaded` 表示模型列表可读。要验证 vtepilot 运行环境里的[独立搜索接口](https://api-docs.deepseek.com/zh-cn/guides/search/)，可在宿主机上使用和窗口相同的配置。下面的命令最多发起一次真实搜索，可能计费，无需启动本地模型。普通 `--check` 仍只检查握手。

```sh
./vtepilot --check-search 'FastFlowLM 最新版'
```

成功时列出来源链接。失败时可根据提示排查。分享诊断结果时只需提供错误类别或 HTTP 状态码，请勿粘贴凭据。

| 看到的提示 | 检查项 |
|---|---|
| 搜索未配置、无法读取凭据或 HTTP 401 | 检查同一容器中 dsh 保存的 API Key 或登录状态。只在交互式 Shell 里导出的变量可能对窗口不可见 |
| HTTP 402 | 检查实际用于搜索的 API Key 或账号的余额。请求失败时不会自动改用另一份凭据 |
| HTTP 403、404、429 | 分别检查搜索权限和代理、搜索接口地址、请求频率 |
| 域名解析失败、连接被拒绝、TLS 验证失败或超时 | 在运行 dsh 的环境中检查 DNS、代理、系统时间与证书。单次搜索最多等待约 30 秒 |
| 搜索没有结果 | 在问题里补充软件名、版本或要查的时间范围 |

Distrobox 启动时优先沿用容器启动环境和专用 `~/.local/share/vtepilot/dsh-容器名/.env` 中的代理配置。两者都没有代理设置时，会从容器内普通 `~/.dsh/.env` 读取 `HTTP_PROXY`、`HTTPS_PROXY`、`ALL_PROXY`、`NO_PROXY` 及其小写形式。该步骤不执行文件中的命令，也不导入其他变量。随附启动器通过容器内的转发进程把模型请求送到指定服务。更新启动脚本、助手文件或代理配置后请重开窗口。

## 切换模型、输出额度和上下文压缩

使用随附的 dsh 启动器时，桌面版和 TUI 连接时会读取当前服务的 OpenAI 兼容模型列表，也支持 [FLM 的已安装模型列表](https://fastflowlm.com/docs/instructions/server/model_capabilities/)。在输入框下方点模型名即可切换，下一次提问沿用同一会话。新会话使用配置的 `model`。服务没有提供兼容列表时，仍可使用配置的模型。TUI 按 **F9** 切换模型。单次命令行调用沿用配置，不查询列表。

随附预设默认关闭 `minicpm5:15b-a2.5b` 的思考。桌面版和 TUI 根据模型能力显示「深度思考」和「联网搜索」。[FLM 的思考参数](https://fastflowlm.com/docs/instructions/server/reasoning_and_tools/)会影响思考和正文如何使用同一次生成的额度。

默认情况下，随附的适配器在发送普通回复请求前移除 pi-ai 自动补上的输出上限，由模型服务自行决定。**旧配置中明确写过的 `max_tokens` 仍有效**，删除此项就可恢复默认行为。要临时限制当前会话，请到右上角的齿轮菜单中勾选「限制单次输出」，设定数值后点「应用」。

在 TUI 中按 **Ctrl+P**，可以按当前模型支持的选项设置思考强度、单次输出上限或压缩上下文。输入 0 关闭输出上限。详见[终端版会话指南](../docs/tui.md#对话和会话)。

长对话由 dsh 自动压缩，还可在齿轮菜单中点「压缩上下文」。[会话设置说明](../desktop/README.md#模型与会话设置)介绍了摘要使用的模型和保留的记录。
