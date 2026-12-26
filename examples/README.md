# vtepilot 配置模板

在[仓库根目录](../README.md#编译和安装)运行以下命令。终端版将 `./vtepilot` 换成 `./vtepilot-tui` 即可。只想看看界面时，可以先用[离线示例](../README.md#离线试用)。

## 选择模型服务

下列模板都用 Docker 运行 DeepSeek Harness，首次使用请先[构建镜像](../agents/README.md#2-选择后端)。模型服务可以独立运行在本机或远程。所有模板均设为手动回传终端结果。

| 模板 | 如何填写 |
| --- | --- |
| [DeepSeek](deepseek.json) | 已按[官方文档](https://api-docs.deepseek.com/zh-cn/)填写 `https://api.deepseek.com` 和 `deepseek-flash`。启动时传入 API Key |
| [llama.cpp](llama-cpp.json) | 填入服务根地址并带上 `/v1`。预设的 `local` 对应 [llama-server](https://github.com/ggml-org/llama.cpp/blob/master/tools/server/README.md) 的 `--alias local`，使用其他别名时修改 `model` |
| [Unsloth Studio](unsloth.json) | 填入 [Studio 的 OpenAI 兼容地址](https://unsloth.ai/docs/basics/api)和已加载的模型 ID。使用 Studio 的「Settings → API」创建的密钥 |
| [FastFlowLM](fastflowlm.json) | 填入 FLM 服务地址并带上 `/v1`。从[模型列表](https://fastflowlm.com/docs/instructions/server/model_capabilities/)选择 `installed` 为 `true` 的模型，复制其 `id` |
| [Ollama](ollama.json) | 填入 [OpenAI 兼容地址](https://docs.ollama.com/api/openai-compatibility)并带上 `/v1`。用 [`ollama ls`](https://docs.ollama.com/cli) 查看已安装的模型，复制完整名称和标签 |
| [其他 OpenAI 兼容服务](../config.example.json) | 填入 API 根地址和服务端提供的模型 ID。服务需支持流式 Chat Completions |

## 使用本地模型

以 Ollama 为例，先复制模板。仓库会忽略根目录下的 `config.local.json`。

```bash
cp -i examples/ollama.json config.local.json
```

用编辑器打开 `config.local.json`，填完所有空字符串再启动。不同服务共用相同的 JSON 格式，模板中的空值需要替换成自己的设置。

- `endpoint` 填写模型 API 根地址，包含协议、主机、端口和 API 前缀。若服务提供的是 `/v1/chat/completions`，地址填到 `/v1` 即可。
- `model` 填写模型 ID。按服务实际分配给单个会话的上下文大小调整 `context`。
- `--check` 只验证后端握手。要验证模型能否回答，可以在启动后提问，或使用 `--ask`。

```bash
./vtepilot --config config.local.json --check
./vtepilot --config config.local.json
```

## 使用 API Key

以下 Bash 示例只给这次启动传入密钥。输入时不会回显。使用 Unsloth Studio 时，把配置路径换成填好的本地副本，并输入对应服务的密钥。

```bash
(
  read -rs -p 'API Key ' key
  printf '\n'
  VTEPILOT_MODEL_KEY="$key" ./vtepilot --config examples/deepseek.json
)
```

请勿把密钥写进模板。使用远程服务时，提问和主动回传的内容会发往该服务，调用可能产生费用。[模型认证和联网搜索凭据](../agents/README.md#api-key-和设置保存)分别配置。

## 更换运行环境

- 使用 [Bubblewrap](bwrap.json) 时，`harness` 填宿主机已构建的 dsh 根目录绝对路径。
- 使用 [Distrobox](distrobox.json) 时，`harness` 填容器内的绝对路径，`command` 数组最后一个空字符串填容器名。模型地址也要能从容器内访问。

这两个模板都需要填写 `endpoint` 和 `model`。具体依赖和命令见[后端配置](../agents/README.md#2-选择后端)。
