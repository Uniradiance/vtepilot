# 第三方许可声明

vtepilot 自身的代码和文档采用 [MIT 许可证](LICENSE)。下列依赖各自保留原有版权和许可。安装后可在 `share/vtepilot/` 下离线查阅本声明及 `licenses/` 中的许可文本。再分发不同版本或额外组件时，请核对实际发布的文件及其上游声明。

## 编译和运行库

两个版本都使用以下库。

| 组件 | 用途 | 许可与版权声明 |
| --- | --- | --- |
| [MD4C](https://github.com/mity/md4c) | Markdown 解析 | [MIT](licenses/md4c.md) |
| [JsonCpp](https://github.com/open-source-parsers/jsoncpp) | JSON 读写 | [MIT 及公有领域声明](licenses/jsoncpp.txt) |
| [utf8proc](https://github.com/JuliaStrings/utf8proc) | Unicode 文本处理 | [MIT 及 Unicode 数据许可](licenses/utf8proc.md) |
| [yaml-cpp](https://github.com/jbeder/yaml-cpp) | YAML 解析 | [MIT](licenses/yaml-cpp.txt) |

**TUI** 使用 [libvterm](https://www.leonerd.org.uk/code/libvterm/)（[MIT](licenses/libvterm.txt)）在终端内显示交互式 Shell。

**桌面版** 使用下列组件。GTK、VTE 等共享库及其在 vtepilot 中的使用受表中所列许可约束。具体的图形库依赖取决于系统的 GTK 构建。

| 组件 | 用途 | 许可与版权声明 |
| --- | --- | --- |
| [GTK 4](https://docs.gtk.org/gtk4/) | 窗口和控件 | [LGPL-2.1-or-later](licenses/LGPL-2.1.txt) |
| [VTE](https://gnome.pages.gitlab.gnome.org/vte/gtk4/) | 内嵌终端 | [LGPL-3.0-or-later](licenses/LGPL-3.0.txt)，含 [GPL 3](licenses/GPL-3.0.txt) 条款 |
| [PCRE2](https://github.com/PCRE2Project/pcre2) | 使用头文件中的匹配选项，通过 VTE 匹配路径和网址 | [BSD-3-Clause WITH PCRE2-exception](licenses/pcre2.md)，SLJIT 采用 [BSD-2-Clause](licenses/sljit.txt) |
| [GLib、GObject 和 GIO](https://docs.gtk.org/glib/) | 事件、对象和系统服务 | [LGPL-2.1-or-later](licenses/LGPL-2.1.txt) |
| [Pango](https://docs.gtk.org/Pango/) 和 [GdkPixbuf](https://github.com/GNOME/gdk-pixbuf) | 排版和图像处理 | [LGPL-2.1-or-later](licenses/LGPL-2.1.txt)，部分头文件标明 [LGPL-2.0-or-later](licenses/LGPL-2.0.txt) |
| [Cairo](https://www.cairographics.org/) | 绘制界面 | [LGPL-2.1-only](licenses/LGPL-2.1.txt) 或 [MPL-1.1](licenses/MPL-1.1.txt) |
| [Graphene](https://github.com/ebassi/graphene) | 坐标和几何计算 | [MIT](licenses/graphene.txt) |
| [HarfBuzz](https://github.com/harfbuzz/harfbuzz) | 文字整形 | [Old MIT](licenses/harfbuzz.txt) |
| [Vulkan Loader](https://github.com/KhronosGroup/Vulkan-Loader) | 部分 GTK 构建使用的图形加载器 | [Apache-2.0](licenses/Apache-2.0.txt) |

部分公共头文件的版权声明如下。

- `gtk/gtk.h` 和 `glib.h` — Copyright (C) 1995-1997 Peter Mattis, Spencer Kimball and Josh MacDonald
- `vte/vte.h` — Copyright (C) 2001,2002,2003,2009,2010 Red Hat, Inc.
- `pcre2.h` — Copyright (c) 2016-2024 University of Cambridge。三条 BSD 条款和免责声明见 [PCRE2 许可](licenses/pcre2.md)。

## 分发桌面版

桌面版默认动态链接系统提供的 GTK 4 和 VTE。用户可以替换为接口兼容的修改版，也可以为调试这些修改进行逆向工程。发布二进制时请一并保留 `LICENSE`、`THIRD_PARTY_NOTICES.md` 和 `licenses/`。

使用 `VTE_ROOT` 或自动检测到 `build/desktop/` 中的本地 VTE 时，`make install` 会把 `libvte-2.91-gtk4.so.0` 复制到 `lib/vtepilot/`。若对外分发这份库，请保留该版本的版权和许可声明，并按 [LGPL 3 第 4 条](licenses/LGPL-3.0.txt)及 [GPL 3 第 6 条](licenses/GPL-3.0.txt)提供完整对应源码，包括适用的补丁和构建脚本。网络发布时可在二进制下载处免费提供对应源码。`make dist` 生成的 vtepilot 源码包不包含 VTE 库或其源码。

## 后端与外部程序

随附的启动器和预设可调用 [DeepSeek Harness](https://github.com/deepseek-ai/deepseek-harness)（[MIT](licenses/deepseek-harness.txt)）。[Containerfile](agents/Containerfile) 在构建镜像时另行安装 `@deepseek-ai/dsh`。Distrobox 适配器在复用密钥时会调用 Harness 环境里的 [yaml](https://github.com/eemeli/yaml)（[ISC](licenses/yaml.txt)）。

以下程序由运行环境按需提供。vtepilot 源码包不含这些程序、预构建镜像或模型权重。

| 使用场景 | 外部程序及许可 |
| --- | --- |
| 交互终端与远程连接 | Bash（[GPL-3.0-or-later](licenses/GPL-3.0.txt)）、[Zsh](https://github.com/zsh-users/zsh/blob/master/LICENCE)、[OpenSSH](https://github.com/openssh/openssh-portable/blob/master/LICENCE) |
| 脚本和包管理 | [Node.js 及其依赖](https://github.com/nodejs/node/blob/main/LICENSE)、[pnpm](https://github.com/pnpm/pnpm/blob/main/LICENSE) |
| 后端运行环境 | [Bubblewrap](https://github.com/containers/bubblewrap/blob/main/COPYING)、[Docker CLI](https://github.com/docker/cli/blob/master/LICENSE)、[Podman](https://github.com/podman-container-tools/podman/blob/main/LICENSE)、[Distrobox](https://github.com/89luca89/distrobox)（[GPL 3](licenses/GPL-3.0.txt)） |

发布自建镜像时，请按实际镜像核对 [Node.js 基础镜像中的系统软件](https://hub.docker.com/_/node)、dsh 和 npm 依赖的许可、声明及源码分发要求。
