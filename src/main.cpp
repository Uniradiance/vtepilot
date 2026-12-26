#include "base.hpp"
#include "services.hpp"
#include <iostream>

namespace vtepilot {
static void usage() {
#ifdef VTEPILOT_DESKTOP
    std::cout << R"(vtepilot · 桌面窗口

  vtepilot [--terminal] [--config FILE] [--shell bash|zsh]
  vtepilot --check [--config FILE]
  vtepilot --check-search '关键词' [--config FILE]
  vtepilot --ask '问题' [--search] [--config FILE]

--terminal  启动时直接进入终端模式，终端占满当前窗口
Ctrl+, 设置模型服务    Ctrl+M 切换服务和模型    Ctrl+1 至 Ctrl+9 直达服务    Ctrl+0 启动配置
默认读取用户配置。可在终端列表中连接 SSH。
)";
#else
    std::cout << R"(vtepilot · 终端对话

  vtepilot-tui [--config FILE] [--shell bash|zsh]
  vtepilot-tui --ask '问题' [--search] [--config FILE]
  vtepilot-tui --check [--config FILE]       只检查后端握手
  vtepilot-tui --check-search '关键词' [--config FILE]
                                             只发一次搜索，可能计费
  vtepilot-tui --help

在当前终端同时打开对话和 Shell。输入问题后按 Enter 发送。
收到建议后，留空输入框按 Enter 填入。核对命令后，在 Shell 再按回车执行。

Ctrl+B 会话列表   Ctrl+K 搜索   Ctrl+N 新建   Ctrl+P 对话操作   Ctrl+Y 编辑或引用
Ctrl+T 切换对话和终端    F8 切换布局    F1 帮助    F7 服务    Ctrl+Q 退出
)";
#endif
}

static Settings defaults() {
    Settings s;
    auto bin = fs::canonical("/proc/self/exe");
    s.bin = bin;
    fs::path root = bin.parent_path();
    if (!fs::is_regular_file(root / "shell/bash.rc"))
        root = root.parent_path() / "share/vtepilot";
    s.data = root;
    s.shell = fs::path(env("SHELL", "/bin/bash")).filename() == "zsh" ? "zsh" : "bash";
    s.config = env("VTEPILOT_CONFIG");
    if (s.config.empty()) {
        auto f = fs::path(env("XDG_CONFIG_HOME", env("HOME") + "/.config")) / "vtepilot/config.json";
        if (fs::is_regular_file(f))
            s.config = f;
    }
    return s;
}

static int run(int argc, char** argv) {
    signals();
    string op = "launch", prompt;
    std::optional<string> search_check;
    auto s = defaults();
    int i = 1;
    if (argc > 1 && (string_view(argv[1]) == "shell" || string_view(argv[1]) == "panel")) {
        op = argv[1];
        ++i;
    }
    if (argc == 3 && string_view(argv[1]) == "take")
        return take_main(argv[2]);
#ifdef VTEPILOT_DESKTOP
    if (argc == 3 && string_view(argv[1]) == "take-path")
        return take_main(argv[2], nullptr, true);
#endif
    if (argc == 4 && string_view(argv[1]) == "take-run")
        return take_main(argv[2], argv[3]);
    for (; i < argc; ++i) {
        string flag = argv[i];
        auto value = [&]() -> string {
            if (++i >= argc)
                throw std::runtime_error(flag + " 缺少参数");
            return argv[i];
        };
        if (flag == "--config")
            s.config = value();
        else if (flag == "--shell")
            s.shell = value();
        else if (flag == "--socket")
            s.socket = value();
#ifdef VTEPILOT_DESKTOP
        else if (flag == "--terminal")
            s.start_in_terminal = true;
        else if (flag == "--ssh" && op == "shell") {
            s.ssh = value();
            s.control = value();
        }
#endif
        else if (flag == "--search") {
            // Keep the explicit modes accepted by existing --ask scripts.
            s.search = SearchMode::automatic;
            if (i + 1 < argc && string_view(argv[i + 1]) == "manual") {
                ++i;
                s.search = SearchMode::manual;
            } else if (i + 1 < argc && string_view(argv[i + 1]) == "auto")
                ++i;
        } else if (flag == "--check-search") {
            if (search_check)
                throw std::runtime_error("一次只能检查一个搜索词");
            search_check = trim(value());
            if (search_check->empty() || search_check->find_first_of("\r\n") != string::npos)
                throw std::runtime_error("请提供一行公开搜索关键词");
        } else if (flag == "--ask") {
            op = "ask";
            prompt = value();
            if (trim(prompt).empty())
                throw std::runtime_error("问题不能为空");
        } else if (flag == "--check")
            op = "check";
        else if (flag == "--help" || flag == "-h") {
            usage();
            return 0;
        } else
            throw std::runtime_error("不支持的选项 " + flag);
    }
    if (s.search != SearchMode::off && op != "ask")
        throw std::runtime_error("--search 仅用于 dsh 的 --ask 提问");
    if (search_check) {
        if (op != "launch")
            throw std::runtime_error("--check-search 请单独用于 dsh 搜索诊断");
        op = "check";
        s.search = SearchMode::check;
        prompt = std::move(*search_check);
    }
    if (op == "launch")
        op = "panel";
#ifdef VTEPILOT_DESKTOP
    if (s.start_in_terminal && op != "panel")
        throw std::runtime_error("--terminal 仅用于启动桌面窗口");
#endif
    if (s.shell != "bash" && s.shell != "zsh")
        throw std::runtime_error("--shell 支持 bash 或 zsh");
    if (op == "shell") {
        if (s.socket.empty())
            throw std::runtime_error("请从 vtepilot 启动配对终端");
        return shell_main(s);
    }
    configure(s, op == "panel" && s.socket.empty());
    if (op == "panel")
        return panel_main(s);
    return check_backend(s, prompt);
}
} // namespace vtepilot

int main(int argc, char** argv) {
    try {
        return vtepilot::run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "vtepilot · " << vtepilot::visible(e.what(), false) << "\n";
        return 1;
    }
}
