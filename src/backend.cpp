#include "backend.hpp"
#include "model_link.hpp"
#include "services.hpp"
#include <yaml-cpp/yaml.h>

#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

namespace vtepilot {
static constexpr size_t max_reply_bytes = 256 * 1024;

namespace {
struct Pipe {
    Fd rd, wr;

    Pipe() {
        int p[2];
        if (pipe2(p, O_CLOEXEC) < 0)
            sys_error("pipe");
        rd.reset(p[0]);
        wr.reset(p[1]);
    }
};

// Read just the official API key. Never mount the user's dsh home or pass
// account grants, search credentials or arbitrary .env settings to a model.
string dsh_key() {
    const auto home = fs::path(env("DSH_HOME", env("HOME") + "/.dsh"));
    const auto path = home / ".credentials.yaml";
    try {
        if (fs::exists(path)) {
            auto doc = YAML::Load(read_file(path, 1024 * 1024));
            if (doc["version"].as<int>(0) == 1) {
                auto key = doc["refs"]["DEEPSEEK_API_KEY"].as<string>("");
                if (!key.empty())
                    return key;
            }
        }
    } catch (const std::exception&) {
        dprintf(STDERR_FILENO, "无法读取 dsh 保存的 API Key，请检查凭据文件");
        _exit(1);
    }
    return env("DEEPSEEK_API_KEY");
}

void child_environment(const Settings& s) {
    // Do not propagate the bridge, Kitty controls, user API credentials, or
    // terminal authentication data to the backend process.
    vector<std::pair<string, string>> keep;
    for (const char* k : {"HOME", "USER", "LOGNAME", "PATH", "XDG_RUNTIME_DIR"})
        if (auto v = getenv(k))
            keep.emplace_back(k, v);
    string key = s.model_key;
    if (s.auth.empty() || s.auth == "env")
        key = env("VTEPILOT_MODEL_KEY");
    if (s.auth == "dsh" && s.host_relay && s.endpoint == deepseek_api) {
        key = dsh_key();
        keep.emplace_back("VTEPILOT_DSH_HOME", env("DSH_HOME", env("HOME") + "/.dsh"));
    }
    if (s.auth == "env" && key.empty()) {
        dprintf(STDERR_FILENO, "未设置模型服务密钥环境变量");
        _exit(1);
    }
    if (!key.empty())
        keep.emplace_back("VTEPILOT_MODEL_KEY", key);
    // Only the isolated launchers run the dedicated host relay. Do not forward
    // its credential to stdio plugins, dsh, or the user's terminal.
    if (s.isolated())
        for (const char* k : {"VTEPILOT_SEARCH_KEY", "VTEPILOT_SEARCH_ENDPOINT"})
            if (auto v = getenv(k))
                keep.emplace_back(k, v);
    clearenv();
    for (auto& [k, v] : keep)
        setenv(k.c_str(), v.c_str(), 1);
    setenv("LANG", "C.UTF-8", 1);
    setenv("NO_COLOR", "1", 1);
    setenv("DSH_TELEMETRY_DISABLED", "1", 1);
    setenv("VTEPILOT_ENGINE", s.engine.c_str(), 1);
    setenv("VTEPILOT_HARNESS", s.source.c_str(), 1);
    setenv("VTEPILOT_IMAGE", s.image.c_str(), 1);
    setenv("VTEPILOT_ENDPOINT", s.endpoint.c_str(), 1);
    setenv("VTEPILOT_MODEL", s.model.c_str(), 1);
    setenv("VTEPILOT_CONTEXT", std::to_string(s.context).c_str(), 1);
    setenv("VTEPILOT_MAX_TOKENS", s.max_tokens ? std::to_string(s.max_tokens).c_str() : "", 1);
    setenv("VTEPILOT_DESKTOP", s.probe ? "probe" : s.interactive ? "1" : "0", 1);
    setenv("VTEPILOT_AUTH", s.auth.c_str(), 1);
    setenv("VTEPILOT_SERVICE_ID", s.service_id.c_str(), 1);
    if (s.isolated() && !s.session_dir.empty())
        setenv("VTEPILOT_SESSION_DIR", s.session_dir.c_str(), 1);
}

// Only this private leaf is writable by the isolated backend. Never bind a
// symlink or a shared directory as the session store.
void prepare_store(const fs::path& path) {
    const auto profile = path.parent_path();
    const auto base = profile.parent_path();
    fs::create_directories(base.parent_path());
    for (const auto& dir : {base, profile, path}) {
        if (mkdir(dir.c_str(), 0700) && errno != EEXIST)
            sys_error("创建会话目录");
        struct stat st{};
        if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & (dir == path ? 077 : 022)))
            throw std::runtime_error("请检查会话目录的所有者和权限 · " + dir.string());
    }
}

string clean_problem(string_view msg) {
    if (sensitive(msg))
        return "后端错误消息含敏感信息，已隐藏";
    return crop(visible(trim(msg), false), 600);
}

// Never display arbitrary provider text from the wire, even in exported notes.
string search_failure(string_view code) {
    if (code == "credential")
        return "无法读取搜索凭据，请检查 dsh 登录或 API Key";
    if (code == "provider")
        return "dsh 搜索服务未就绪，请检查搜索预设与 Harness 版本";
    if (code == "timeout")
        return "搜索超时，请检查网络和代理";
    if (code == "dns")
        return "域名解析失败，请检查 DNS 和代理";
    if (code == "refused")
        return "连接被拒绝，请检查搜索地址和代理端口";
    if (code == "tls")
        return "TLS 验证失败，请检查证书和系统时间";
    if (code == "network")
        return "未连上搜索服务，请检查网络和代理";
    if (code == "response")
        return "搜索响应格式异常，请检查搜索地址与 Harness 版本";
    if (code.size() == 8 && code.starts_with("http-") && (code[5] == '4' || code[5] == '5') &&
        code.find_first_not_of("0123456789", 6) == string_view::npos) {
        const string http = "HTTP " + string(code.substr(5)) + " · ";
        if (code == "http-401")
            return http + "搜索凭据被拒绝，请检查 dsh 登录或 API Key";
        if (code == "http-402")
            return http + "请检查搜索所用账号或 API Key 的余额";
        if (code == "http-403")
            return http + "搜索访问被拒绝，请检查权限和代理";
        if (code == "http-404")
            return http + "找不到搜索接口，请检查 DeepSeek 服务地址";
        if (code == "http-429")
            return http + "搜索限流，请稍后再试";
        if (code == "http-408" || code == "http-504")
            return http + "搜索请求超时";
        return http + (code[5] == '5' ? "搜索服务或网关异常" : "搜索请求被拒绝");
    }
    return "dsh 未提供可识别的错误原因";
}

struct SearchTurn {
    SearchMode mode = SearchMode::off;
    int sequence = 0;
    string prompt, call, status, failure;
    vector<string> sources;
    bool unauthorized = false, started = false, returned = false, final_text = false;

    const char* name() const {
        if (mode == SearchMode::check)
            return "check";
        return mode == SearchMode::manual ? "manual" : "auto";
    }

    void observe_tool_call(const J& item) {
        if (mode != SearchMode::automatic || !call.empty() || field(item, "type") != "tool-call" ||
            field(item, "name") != "web_search" || field(item, "id").empty()) {
            unauthorized = true;
            return;
        }
        call = field(item, "id");
    }

    void event(const string& type, const J& data) {
        if (type == "tool/call" && !started && !call.empty() && field(data, "callId") == call &&
            field(data, "name") == "web_search") {
            started = true;
        } else if (type == "tool/result" && started && !returned &&
                   field(data["message"], "toolCallId") == call) {
            returned = true;
            if (boolean(data["message"], "isError", true) && status != "blocked")
                status = "failed";
        } else
            unauthorized = true;
    }

    void update(const J& p) {
        // The SDK tool/result and the adapter notification may arrive in either order.
        const auto next = field(p, "status");
        if (status == "blocked" || (status == "failed" && next != "failed" && next != "blocked"))
            return;
        status = next;
        if (status == "failed")
            failure = field(p, "reason");
        sources.clear();
        if (status != "done" || !p["urls"].isArray())
            return;
        for (const auto& item : p["urls"]) {
            if (!item.isString() || sources.size() >= 3)
                break;
            const auto url = item.asString();
            if (url.size() <= 1024 && (url.starts_with("https://") || url.starts_with("http://")) &&
                visible(url, false) == url && !sensitive(url))
                sources.push_back(url);
        }
    }

    string problem() const {
        if (unauthorized)
            return "检测到未授权的工具调用，请检查独立预设和宿主插件。";
        if (mode == SearchMode::off || (mode == SearchMode::automatic && call.empty()))
            return {};
        const string suffix = mode == SearchMode::check ? "" : "。未能联网核实，代码块仅供阅读";
        if (status == "failed")
            return "搜索失败 · " + search_failure(failure) + suffix;
        if (status == "empty")
            return "搜索没有结果，试试更具体的关键词" + suffix;
        if (status == "blocked")
            return "已阻止发送不合适的搜索词，代码块仅供阅读";
        if (status != "done")
            return "搜索未完成，未收到 dsh 的检索结果" + suffix;
        if (sources.empty())
            return "搜索返回的来源均不可用" + suffix;
        if (!call.empty() && (!returned || !final_text))
            return "检索后未收到完整回答" + suffix;
        return {};
    }
};
} // namespace

class Stdio final : public Backend {
    const bool plugin, probe;
    std::unique_ptr<ModelLink> link;
    pid_t pid = -1;
    Fd input, output, errors;
    string inbox, outbox, diagnostics;
    const string provider;
    bool can_cancel = false;
    int prepare = 0, selection = 0, cancellation = 0, rename_request = 0, compact_request = 0;
    int id = 0, init = 0, prompt_id = 0, waiter = 0;
    int history_request = 0, resume_request = 0;
    string history_target;
    Millis history_deadline = 0, rename_deadline = 0;
    Millis deadline = 0;
    string response, reason, error;
    SearchTurn search;

    int request(const string& method, const J& params = J()) {
        J msg;
        msg["id"] = ++id;
        msg["jsonrpc"] = "2.0";
        msg["method"] = method;
        if (!params.isNull())
            msg["params"] = params;
        outbox += event_line(msg);
        return id;
    }

    void finish() {
        if (response.size() > max_reply_bytes) {
            response = prefix_bytes(response, max_reply_bytes);
            error = "回复超过 256 KiB，仅展示前段";
        }
        // Only locally formatted search issues are safe to include in notes.
        const bool checked = error.empty();
        if (checked)
            error = search.problem();
        const bool search_notice = checked && search.mode != SearchMode::off && !error.empty();
        if (error.empty() && response.empty())
            error = "没有收到文本回复";
        answer = Reply{std::move(response), std::move(error), std::move(search.sources), search_notice};
        search = {};
        cancelling = false;
        preview = {};
        state = Status::ready;
    }

    void stream(const J& p) {
        auto kind = field(p, "kind");
        if (kind == "compaction" && !plugin) {
            preview.compacting = boolean(p, "active");
        } else if (kind == "start") {
            // Retries and new attempts replace any provisional text.
            preview.text.clear();
            preview.thinking_chars = 0;
            preview.clipped = false;
            ++preview.revision;
        } else if (kind == "thinking") {
            int count = number(p, "chars");
            if (count > 0)
                preview.thinking_chars += size_t(count);
        } else if (kind == "text" && !preview.clipped) {
            auto delta = field(p, "text");
            if (delta.empty())
                return;
            size_t room = max_reply_bytes - preview.text.size();
            preview.clipped = delta.size() > room;
            preview.text.append(delta, 0, start_byte(delta, room));
            ++preview.revision;
        }
    }

    static void reasoning(ModelInfo& model, const J& info) {
        if (!info.isObject() || !info["efforts"].isArray() || info["efforts"].size() > 12)
            return;
        vector<string> levels;
        for (const auto& item : info["efforts"]) {
            const string level = field(item, "id");
            if (level.empty() || level.size() > 24 ||
                level.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != string::npos)
                return;
            levels.push_back(level);
        }
        model.efforts = std::move(levels);
        const auto level = field(info, "defaultEffort");
        if (model.supports(level))
            model.default_effort = level;
    }

    void capabilities(const J& p) {
        if (plugin || field(p, "provider") != provider || field(p, "model") != models.front().id)
            return;
        can_cancel = boolean(p, "cancel");
        can_search = boolean(p, "search");
        can_history = boolean(p, "history");
        can_rename = can_history && boolean(p, "rename");
        can_compact = boolean(p, "compact");
        can_limit = boolean(p, "outputLimit");
        const auto& rows = p["models"];
        if (rows.isArray() && !rows.empty() && rows.size() <= 128 &&
            field(rows[0], "id") == models.front().id) {
            vector<ModelInfo> list;
            for (const auto& row : rows) {
                ModelInfo m{field(row, "id"), number(row, "context"), boolean(row, "tools")};
                if (m.id.empty() || m.id.size() > 256 || visible(m.id, false) != m.id || m.context < 1024 ||
                    std::any_of(
                        list.begin(), list.end(), [&](const auto& other) { return other.id == m.id; }))
                    return;
                reasoning(m, row["reasoning"]);
                list.push_back(std::move(m));
            }
            models = std::move(list);
        } else
            reasoning(models.front(), p["reasoning"]);
        choice = defaults();
    }

    int control(bool cancel, const string& title = {}) {
        J msg;
        msg["jsonrpc"] = "2.0";
        msg["method"] = "vtepilot/control";
        auto& p = msg["params"];
        p["sessionId"] = session;
        p["sequence"] = ++id;
        if (cancel)
            p["cancel"] = true;
        else if (compacting)
            p["compact"] = true;
        else if (!title.empty())
            p["title"] = title;
        else if (search.mode != SearchMode::off) {
            p["search"]["mode"] = search.name();
            if (search.mode == SearchMode::manual || search.mode == SearchMode::check)
                p["search"]["query"] = trim(search.prompt.substr(0, search.prompt.find('\n')));
        } else if (changing) {
            if (models.size() > 1 || can_limit)
                p["model"] = changing->model;
            if (can_limit)
                p["maxTokens"] = changing->max_tokens;
            p["effort"] = changing->effort;
        }
        outbox += event_line(msg);
        return id;
    }

    void prepare_session() {
        // The SDK creates the agent lazily. A directory read activates it even
        // before the first question, without generating a model request.
        J params;
        params["sessionId"] = session;
        prepare = request("session/working-directory/get", params);
        deadline = now() + 15000;
    }

    void send_prompt(const string& text) {
        J p;
        p["sessionId"] = session;
        if (plugin) {
            p["text"] = text;
            prompt_id = request("prompt", p);
        } else {
            J block;
            block["type"] = "text";
            block["text"] = text;
            p["contentBlocks"].append(block);
            prompt_id = request("session/prompt", p);
        }
        deadline = now() + 300000;
    }

    void process(const J& msg) {
        if (field(msg, "jsonrpc") != "2.0")
            throw std::runtime_error("后端未返回 JSON-RPC 2.0");
        auto method = field(msg, "method");
        if (!method.empty() && msg.isMember("id")) {
            // No inbound operation is supported, even when the remote claims
            // to be a permission or human-input service.
            J refused;
            refused["jsonrpc"] = "2.0";
            refused["id"] = msg["id"];
            refused["error"]["code"] = -32601;
            refused["error"]["message"] = "No host tools available";
            outbox += event_line(refused);
            if (outbox.size() > 262144)
                throw std::runtime_error("后端请求过多");
            return;
        }
        if (!method.empty()) {
            if (method == "vtepilot/capabilities") {
                capabilities(msg["params"]);
                return;
            }
            if (method == "vtepilot/history-result") {
                const auto& page = msg["params"];
                if (history_request && number(page, "sequence") == history_request &&
                    page["sessionId"] == history_target) {
                    history_request = 0;
                    history_page = page;
                }
                return;
            }
            if (method == "vtepilot/ack") {
                const auto& ack = msg["params"];
                if (field(ack, "sessionId") != session)
                    return;
                int sequence = number(ack, "sequence");
                if (search.sequence && sequence == search.sequence && !search.prompt.empty()) {
                    if (ack.isMember("error") || field(ack, "search") != search.name()) {
                        error = clean_problem(field(ack, "error", "启用搜索失败"));
                        finish();
                    } else if (cancelling) {
                        cancellation = control(true);
                    } else if (search.mode == SearchMode::check) {
                        if (search.status == "done" && !search.sources.empty())
                            response = "搜索成功 · 收到 " + std::to_string(search.sources.size()) +
                                       " 条来源，未请求模型";
                        finish();
                    } else {
                        send_prompt(search.prompt);
                        search.prompt.clear();
                    }
                } else if (rename_request && sequence == rename_request) {
                    saved_title = ack.isMember("error") ? "" : trim(visible(field(ack, "title"), false));
                    rename_request = 0;
                } else if (compact_request && sequence == compact_request) {
                    const auto& result = ack["compact"];
                    const int count = number(result, "items", -1);
                    if (ack.isMember("error") || count < 0)
                        compaction_result = clean_problem(field(ack, "error", "压缩上下文失败"));
                    else if (count == 0)
                        compaction_result = "暂时没有可压缩的历史消息";
                    else
                        compaction_result = "已将 " + std::to_string(count) + " 条历史消息压缩为摘要";
                    compact_request = cancellation = 0;
                    compacting = cancelling = false;
                    preview = {};
                    state = Status::ready;
                } else if (selection && sequence == selection && changing) {
                    if (!ack.isMember("error") && field(ack, "effort") == changing->effort &&
                        (models.size() == 1 || field(ack, "model") == changing->model) &&
                        (!can_limit || number(ack, "maxTokens", -1) == changing->max_tokens))
                        choice = *changing;
                    else
                        answer = Reply{"", "模型设置未生效 · " +
                                               clean_problem(field(ack, "error", "后端确认不匹配"))};
                    selection = 0;
                    changing.reset();
                } else if (cancellation && sequence == cancellation) {
                    cancellation = 0;
                    if (!search.prompt.empty()) {
                        if (ack.isMember("error"))
                            throw std::runtime_error("未能取消搜索");
                        error = "已停止生成";
                        finish();
                    } else if (ack.isMember("error"))
                        cancelling = false;
                }
                return;
            }
            if (state != Status::busy)
                return;
            const auto& p = msg["params"];
            if (!p.isObject() || field(p, "sessionId") != session)
                return;
            if (method == "vtepilot/stream") {
                stream(p);
                return;
            }
            if (plugin)
                return;
            if (method == "vtepilot/search" && search.sequence && number(p, "sequence") == search.sequence) {
                search.update(p);
                preview.searching = search.status == "running";
                return;
            }
            if (method != "session.event")
                return;
            const J& ev = p["event"];
            auto type = field(ev, "type");
            if (type == "assistant/message") {
                response.clear();
                const auto& content = ev["data"]["message"]["content"];
                if (!content.isArray())
                    throw std::runtime_error("模型消息格式错误");
                for (const auto& block : content) {
                    auto kind = field(block, "type");
                    if (kind == "text")
                        response += field(block, "text");
                    if (kind.starts_with("tool"))
                        search.observe_tool_call(block);
                }
                if (!search.call.empty() && !search.returned)
                    response.clear();
                search.final_text = !response.empty();
            } else if (type == "tool/call" || type == "tool/result") {
                search.event(type, ev["data"]);
            } else if (type == "turn/end") {
                const auto& r = ev["data"]["reason"];
                reason = field(r, "kind");
                if (reason == "error")
                    error = clean_problem(field(r["error"], "message", "模型请求失败"));
            }
            return;
        }
        int rid = number(msg, "id", -1);
        if (resume_request && rid == resume_request) {
            resume_request = 0;
            if (msg.isMember("error") || !msg["result"].isObject()) {
                const auto detail = lower(field(msg["error"], "message"));
                if (detail.find("already owned") != string::npos || detail.find("locked") != string::npos ||
                    detail.find("already open") != string::npos)
                    resume_error = "此会话正在使用中，请关闭占用它的窗口后重试";
                else
                    resume_error = "无法恢复会话，请检查记录是否存在、是否被占用或更新 dsh 后重试";
            } else
                resume_error = "";
            return;
        }
        if (prepare && rid == prepare) {
            prepare = 0;
            if (search.mode != SearchMode::off) {
                if (msg.isMember("error") || !can_search || cancelling) {
                    error = cancelling ? "已停止生成" : "当前后端不支持搜索，请更新助手预设和启动脚本";
                    finish();
                } else {
                    search.sequence = control(false);
                    if (search.mode == SearchMode::check)
                        deadline = now() + 40000;
                }
            } else if (msg.isMember("error")) {
                changing.reset();
                answer = Reply{"", "无法打开会话以调整模型设置"};
            } else
                selection = control(false);
            return;
        }
        if (rid <= 0 || (rid != init && rid != prompt_id && rid != waiter))
            return;
        if (msg.isMember("error"))
            throw std::runtime_error(clean_problem(field(msg["error"], "message", "后端 RPC 失败")));
        if (!msg["result"].isObject())
            throw std::runtime_error("后端缺少响应");
        if (rid == init) {
            if (plugin && field(msg["result"], "protocol") != "vtepilot/1")
                throw std::runtime_error("后端不支持 vtepilot/1");
            init = 0;
            state = Status::ready;
        } else if (plugin && rid == prompt_id) {
            prompt_id = 0;
            response = field(msg["result"], "text");
            if (!boolean(msg["result"], "complete"))
                error = "插件未确认完整回复，代码块仅供阅读";
            finish();
        } else if (rid == prompt_id) {
            if (field(msg["result"], "messageId").empty())
                throw std::runtime_error("发送未被确认");
            prompt_id = 0;
            J p;
            p["sessionId"] = session;
            waiter = request("session/wait", p);
            if (cancelling)
                cancellation = control(true);
        } else if (rid == waiter) {
            waiter = 0;
            if (cancelling && reason != "completed")
                error = "已停止生成";
            else if (error.empty() && reason == "max-tokens") {
                error = response.empty() && preview.thinking_chars
                            ? "思考时用完了输出额度，未收到正文 · max-tokens"
                            : "回复达到输出上限，内容不完整 · max-tokens";
            } else if (error.empty() && reason != "completed")
                error = "回复未完成 · " + visible(reason, false);
            finish();
        }
    }

    void collect_errors() {
        char b[4096];
        for (int i = 0; i < 8; ++i) {
            ssize_t n = read(errors.n, b, sizeof b);
            if (n == 0)
                errors.reset();
            if (n <= 0)
                break;
            diagnostics.append(b, n);
        }
        if (diagnostics.size() > 8192)
            diagnostics.erase(0, diagnostics.size() - 8192);
    }

    void stop() {
        if (pid <= 0)
            return;
        if (!probe && input && outbox.empty()) {
            request("shutdown");
            flush(input.n, outbox);
        }
        input.reset();
        for (int i = 0; i < 40; i++) {
            if (waitpid(pid, nullptr, WNOHANG) == pid) {
                pid = -1;
                return;
            }
            if (i == 20) {
                kill(-pid, SIGTERM);
                kill(pid, SIGTERM);
            }
            char buf[8192];
            if (output)
                (void)read(output.n, buf, sizeof buf);
            if (errors)
                collect_errors();
            usleep(10000);
        }
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
        }
        pid = -1;
    }

public:
    explicit Stdio(const Settings& s) : plugin(s.plugin), probe(s.probe), provider(s.provider) {
        models.front() = ModelInfo{s.model, s.context};
        default_limit = s.max_tokens;
        choice = defaults();
        if (s.isolated() && !s.session_dir.empty())
            prepare_store(s.session_dir);
        if (s.isolated())
            link = std::make_unique<ModelLink>(s.model_port);
        Pipe in, out, err;
        nonblock(in.wr.n);
        nonblock(out.rd.n);
        nonblock(err.rd.n);
        J p;
        p["model"] = s.model;
        if (s.max_tokens)
            p["maxTokens"] = s.max_tokens;
        if (plugin)
            p["protocol"] = "vtepilot/1";
        else {
            p["cwd"] = s.cwd;
            p["provider"] = s.provider;
            p["approvalRequests"] = false;
        }
        if (!probe)
            init = request("initialize", p);
        deadline = now() + (probe ? 15000 : 60000);
        pid = fork();
        if (pid < 0)
            sys_error("fork");
        if (pid == 0) {
            reset_signals();
            if (setsid() < 0 || dup2(in.rd.n, 0) < 0 || dup2(out.wr.n, 1) < 0 || dup2(err.wr.n, 2) < 0)
                _exit(1);
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            child_environment(s);
            if (link)
                setenv("VTEPILOT_MODEL_SOCKET", link->path().c_str(), 1);
            if (s.host_relay)
                exec_command({"/usr/bin/node", s.data + "/agents/api-link.mjs", s.command.front()});
            exec_command(s.command);
        }
        input = std::move(in.wr);
        output = std::move(out.rd);
        errors = std::move(err.rd);
    }

    ~Stdio() override { stop(); }

    bool rename_session(const string& title) override {
        if (!can_rename || state != Status::ready || changing || rename_request || resume_request ||
            title.empty())
            return false;
        rename_request = control(false, title);
        rename_deadline = now() + 15000;
        return true;
    }

    bool resume_session(const string& target) override {
        if (!can_history || state != Status::ready || changing || history_request || rename_request ||
            resume_request || target.empty())
            return false;
        J params;
        params["sessionId"] = target;
        resume_error.reset();
        resume_request = request("session/resume", params);
        history_deadline = now() + 30000;
        return true;
    }

    bool request_history(const string& target, int offset) override {
        if (!can_history || (state != Status::ready && state != Status::busy) || offset < 0 ||
            history_request || resume_request)
            return false;
        J msg;
        msg["jsonrpc"] = "2.0";
        msg["method"] = "vtepilot/history";
        auto& p = msg["params"];
        p["sessionId"] = history_target = target;
        p["offset"] = offset;
        p["sequence"] = history_request = ++id;
        history_page.reset();
        history_deadline = now() + 30000;
        outbox += event_line(msg);
        return true;
    }

    bool compact() override {
        if (!can_compact || state != Status::ready || changing || resume_request || rename_request)
            return false;
        state = Status::busy;
        compacting = true;
        compact_request = control(false);
        deadline = now() + 300000;
        return true;
    }

    bool select_model(const ModelChoice& target) override {
        const auto* entry = find_model(target.model);
        if (state != Status::ready || changing || resume_request || rename_request || !entry ||
            target == choice || !entry->supports(target.effort) || target.max_tokens < 0 ||
            target.max_tokens > entry->limit_ceiling() ||
            (!can_limit && target.max_tokens != choice.max_tokens))
            return false;
        changing = target;
        prepare_session();
        return true;
    }

    bool cancel_reply() override {
        if (!can_cancel || state != Status::busy || cancelling)
            return false;
        cancelling = true;
        // If the SDK has not accepted this prompt yet, the agent might not
        // exist. Send the cancellation immediately after the prompt receipt.
        if (waiter || compact_request)
            cancellation = control(true);
        return true;
    }

    void watch(vector<pollfd>& fds) const override {
        if (state == Status::failed)
            return;
        fds.push_back({output.n, POLLIN, 0});
        fds.push_back({errors.n, POLLIN, 0});
        if (!outbox.empty())
            fds.push_back({input.n, POLLOUT, 0});
        if (link)
            link->watch(fds);
    }

    void submit(const string& text, SearchMode mode) override {
        if (state != Status::ready || changing || resume_request || rename_request)
            throw std::runtime_error("后端忙");
        preview = {};
        response.clear();
        reason.clear();
        error.clear();
        state = Status::busy;
        search = {};
        if (mode == SearchMode::off)
            send_prompt(text);
        else if (plugin) {
            error = "当前插件不支持搜索";
            finish();
        } else {
            search.mode = mode;
            search.prompt = text;
            prepare_session();
        }
    }

    void pump() override {
        if (state == Status::failed || (probe && state == Status::ready))
            return;
        try {
            if (link)
                link->pump();
            collect_errors();
            if (!flush(input.n, outbox))
                throw std::runtime_error("后端写入通道已关闭");
            char chunk[65536];
            for (int i = 0; i < 16; ++i) {
                auto n = read(output.n, chunk, sizeof chunk);
                if (n < 0 && (errno == EINTR || errno == EAGAIN))
                    break;
                if (n <= 0)
                    throw std::runtime_error("后端已退出");
                inbox.append(chunk, n);
                size_t start = 0;
                for (;;) {
                    auto line = inbox.find('\n', start);
                    if (line == string::npos)
                        break;
                    if (line > start) {
                        const auto msg = parse(string_view(inbox).substr(start, line - start));
                        if (probe) {
                            // A standalone launcher probe returns just model IDs and sizes.
                            models.clear();
                            if (msg["models"].isArray() && msg["models"].size() <= 128)
                                for (const auto& row : msg["models"]) {
                                    string name = field(row, "id");
                                    if (!name.empty() && name.size() <= 256 && visible(name, false) == name)
                                        models.push_back({name, number(row, "contextWindow")});
                                }
                            if (models.empty())
                                throw std::runtime_error("未找到可用模型，请手动填写模型 ID");
                            state = Status::ready;
                            return;
                        }
                        process(msg);
                    }
                    start = line + 1;
                }
                inbox.erase(0, start);
                if (inbox.size() > 8 * 1024 * 1024)
                    throw std::runtime_error("RPC 帧过长");
            }
            if ((state != Status::ready || changing) && now() > deadline)
                throw std::runtime_error("等待后端超时，请检查模型服务");
            if (history_request && now() > history_deadline) {
                history_request = 0;
                history_page.emplace()["error"] = true;
            }
            if (resume_request && now() > history_deadline) {
                resume_request = 0;
                resume_error = "恢复会话超时，请稍后重试";
            }
            if (rename_request && now() > rename_deadline) {
                rename_request = 0;
                saved_title = "";
            }
        } catch (const std::exception& e) {
            collect_errors();
            preview = {};
            changing.reset();
            cancelling = compacting = false;
            problem = clean_problem(e.what());
            if (!diagnostics.empty())
                problem += " · " + clean_problem(suffix_bytes(diagnostics, 680));
            state = Status::failed;
            stop();
        }
    }
};

std::unique_ptr<Backend> make_backend(const Settings& s) {
    return std::make_unique<Stdio>(s);
}

namespace {
// A pipe gets only the canonical answer. An interactive --ask can also show
// incremental text, with a transient counter while waiting for the first word.
class AskOutput {
    const bool terminal = isatty(STDOUT_FILENO) && env("TERM") != "dumb";
    uint64_t revision = 0;
    size_t thinking = 0;
    string shown;

    void clear_progress() {
        if (thinking) {
            std::cout << "\r\x1b[2K" << std::flush;
            thinking = 0;
        }
    }

    void display(string_view text) {
        if (!text.starts_with(shown)) {
            std::cout << "\n[以上预览已撤回]\n";
            shown.clear();
        }
        auto delta = text.substr(shown.size());
        if (!delta.empty()) {
            std::cout << visible(delta) << std::flush;
            shown += delta;
        }
    }

public:
    void update(const LiveReply& live) {
        if (!terminal)
            return;
        if (revision != live.revision) {
            clear_progress();
            display(live.text);
            revision = live.revision;
        }
        if (live.text.empty() && live.thinking_chars && thinking != live.thinking_chars) {
            thinking = live.thinking_chars;
            std::cout << "\r\x1b[2K思考中 · " << thinking << " 字" << std::flush;
        }
    }

    void finish(string_view text) {
        clear_progress();
        display(text);
        if (!text.empty())
            std::cout << '\n';
    }
};
} // namespace

int check_backend(const Settings& s, const string& prompt) {
    auto client = make_backend(s);
    AskOutput output;
    bool sent = false;
    while (!stopping) {
        client->pump();
        if (client->status() == Status::failed) {
            output.finish({});
            std::cerr << client->failure() << "\n";
            return 1;
        }
        if (auto reply = client->receive()) {
            output.finish(reply->text);
            for (const auto& url : reply->sources)
                std::cout << "检索来源 · " << url << "\n";
            if (!reply->error.empty()) {
                std::cerr << reply->error << "\n";
                return 1;
            }
            return 0;
        }
        if (!sent && client->status() == Status::ready) {
            if (prompt.empty()) {
                std::cout << (s.plugin ? "vtepilot/1 握手成功" : "dsh 握手成功，未请求模型") << "\n";
                return 0;
            }
            client->submit(prompt, s.search);
            sent = true;
        }
        if (sent)
            output.update(client->live());
        vector<pollfd> fds;
        client->watch(fds);
        poll(fds.data(), fds.size(), 100);
    }
    output.finish({});
    return 130;
}
} // namespace vtepilot
