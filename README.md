# vtepilot

<img align="right" src="desktop/vtepilot.png" width="72" alt="">

vtepilot 是一款 Linux 终端 AI 助手。你可以在终端旁提问，核对模型建议的命令，再把执行结果发回对话继续排查。桌面版使用 GTK4 / VTE，TUI 在一个终端内同时显示对话和交互式 Bash 或 Zsh。

[桌面使用指南](desktop/README.md) · [终端版使用指南](docs/tui.md) · [配置模板](examples/README.md) · [模型与后端配置](agents/README.md) · [插件协议](docs/protocol.md)

![vtepilot 桌面窗口中的会话列表、Markdown 回复和输入框](desktop/preview.png)

## 编译和安装

在 Linux 上准备 C++20 编译器、Make、pkg-config、MD4C、JsonCpp、utf8proc 和 yaml-cpp。桌面版还需要 GTK4、PCRE2 和 GTK4 版 VTE（`vte-2.91-gtk4`，Arch Linux 包名为 [vte4](https://archlinux.org/packages/extra/x86_64/vte4/)）。TUI 另需 **libvterm**（pkg-config 名为 `vterm`），无需图形库或特定终端模拟器。

在仓库根目录选择一个版本编译。两个版本可以同时安装。

| 版本 | 编译 | 从源码目录启动 | 安装到当前用户 |
| --- | --- | --- | --- |
| 桌面窗口 | `make -j4` | `./vtepilot` | `make install PREFIX="$HOME/.local"` |
| 终端版 TUI | `make -j4 tui` | `./vtepilot-tui` | `make install-tui PREFIX="$HOME/.local"` |

省略 `PREFIX` 时默认安装到 `/usr/local`。程序位于 `bin/`，共用资源位于 `share/vtepilot/`。安装不会改写 Shell 或终端配置。运行 `make dist` 可生成源码包 `build/vtepilot-source.tar.gz`。

vtepilot 采用 [MIT 许可证](LICENSE)。[第三方许可声明](THIRD_PARTY_NOTICES.md)列出了桌面版、TUI 和后端的依赖及再分发注意事项。源码包和两版安装目录都包含这些声明及 `licenses/` 下的许可原文，安装后可在 `share/vtepilot/` 查阅。

## 离线试用

如果本机有 Node.js，编译完成后就可以用[示例插件](examples/plugin.mjs)试用，无需 Docker、模型或 API Key。以下命令在仓库根目录运行。仅编译了 TUI 时，将 `./vtepilot` 换成 `./vtepilot-tui`。

```bash
./vtepilot --config examples/plugin.json --check
./vtepilot --config examples/plugin.json --ask '我在哪里？'
```

第一条命令应显示 `vtepilot/1 握手成功`。第二条会收到固定回复和一条 `pwd` 建议，命令不会自动执行。要在界面中试用，运行 `./vtepilot --config examples/plugin.json`。如果 Node.js 位于其他路径，请调整[示例配置](examples/plugin.json)中的 `/usr/bin/node`。

## 连接模型

1. [准备 DeepSeek Harness 后端](agents/README.md#2-选择后端)。没有配置时默认使用 Docker，需要先构建本地镜像。已有 dsh 时也可用 Bubblewrap 或 Distrobox。通过界面添加 Docker 或 Bubblewrap 服务时，宿主机也需要 Node.js。
2. 运行 `./vtepilot` 后按 **Ctrl+,**，或在 TUI 对话区按 **F7**，添加本地或远程的 OpenAI 兼容模型服务。填写地址、模型名和[认证方式](agents/README.md#api-key-和设置保存)，选择后端后保存。
3. 试着问「我想看根分区还剩多少空间」。核对建议中的 `df -h /`，执行后可预览输出，再决定是否发给模型。

两个版本共用服务设置和支持恢复的 dsh 会话。也可以通过 `--config` 或 `VTEPILOT_CONFIG` 加载配置文件。

### 配置模板

[DeepSeek](examples/deepseek.json) · [llama.cpp](examples/llama-cpp.json) · [Unsloth Studio](examples/unsloth.json) · [FastFlowLM](examples/fastflowlm.json) · [Ollama](examples/ollama.json)

DeepSeek 模板已填好官方地址和模型名。使用本地服务时，把模板复制到仓库根目录的 `config.local.json`，填入 `endpoint` 和 `model`，再运行 `./vtepilot --config config.local.json`。密钥通过 `VTEPILOT_MODEL_KEY` 传入。详见[各服务的填写方法和启动命令](examples/README.md)。

## 在终端里使用

**桌面窗口** 支持多个会话和终端，可[恢复对话](desktop/README.md#恢复会话)、[回传当前屏幕文字](desktop/README.md#截屏回传)或[连接 SSH 和传文件](desktop/README.md#连接-ssh-和传文件)。点「终端执行」后，再点「确认执行」才会运行命令。想先改参数时选「仅填入」。运行 `./vtepilot --terminal` 可直接进入终端模式。

**终端版** 在当前 TTY 运行 `./vtepilot-tui`。按 **Ctrl+B** 打开会话列表、**Ctrl+N** 新建对话、**Ctrl+P** 调整当前对话的模型和思考设置。收到建议后，留空提问框按 **Enter** 填入，检查或编辑命令后再按 **Enter** 执行。结果会出现在对话中，按 **F4** 预览并决定是否发送。**Ctrl+T** 切换对话和 Shell，**F8** 切换下方、右侧、全屏和收起。Windows Terminal 用户可在 WSL 2 或 SSH 登录的 Linux 主机上运行。详见[终端版使用指南](docs/tui.md)。

![终端版在同一屏幕内显示对话、执行结果和 Bash 提示符](docs/preview.png)

**本机命令使用当前用户的权限。** 请先核对命令和工作目录。通过界面添加的服务和随附模板均默认手动回传。终端输出可能含有密钥或其他私人数据，使用前请检查[桌面回传选项](desktop/README.md#回传选项)和[终端版采集范围](docs/tui.md#权限与数据边界)。

## 常见问题

- 若 TUI 无法填入建议，确认提问框和 Shell 提示符均为空、选中的卡片可取回、归档未暂停。检查自定义 Bash `PS0`、`PROMPT_COMMAND`、历史忽略规则和 Zsh `preexec`、`precmd`、ZLE 绑定。Bash 隐藏或忽略的历史项可能无法归档。
- 若只显示“后端离线”，先用同一份配置运行 `--check`，再用 `--ask`。前者排查镜像、命名空间、dsh 预设，后者排查模型服务、密钥、模型名和上下文长度。
- 若显示 `max-tokens`，请检查[单次输出上限](agents/README.md#切换模型输出额度和上下文压缩)。部分模型的思考和正文共用输出额度。已截断的回复只能阅读，不能取回命令。
