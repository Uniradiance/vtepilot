#include "services.hpp"
#include "model_link.hpp"
#include <charconv>
#include <arpa/inet.h>

namespace vtepilot {
static fs::path session_store(const string& profile) {
    const auto root = fs::path(env("XDG_DATA_HOME", env("HOME") + "/.local/share"));
    if (!root.is_absolute())
        throw std::runtime_error("会话存储需要绝对路径，请检查 XDG_DATA_HOME");
    return root / "vtepilot" / ("dsh-" + profile) / "sessions";
}

static Settings read_base(const Settings& launch) {
    Settings s;
    s.bin = launch.bin;
    s.data = launch.data;
    s.shell = launch.shell;
    s.socket = launch.socket;
    s.search = launch.search;
    s.config = launch.config;
    s.interactive = launch.interactive;
    s.start_in_terminal = launch.start_in_terminal;
    J f(Json::objectValue);
    if (!s.config.empty()) {
        s.config = fs::absolute(s.config);
        f = parse(read_file(s.config, 65536));
    }
    if (f.isMember("auto_send") && !f["auto_send"].isBool())
        throw std::runtime_error("auto_send 需要 JSON 布尔值 true 或 false");
    if (f.isMember("persist_sessions") && !f["persist_sessions"].isBool())
        throw std::runtime_error("persist_sessions 需要 JSON 布尔值 true 或 false");
    for (auto k : {"context", "max_tokens", "output_bytes"})
        if (f.isMember(k) && !f[k].isInt())
            throw std::runtime_error(string(k) + " 需要整数");
    for (auto k : {"provider", "model", "backend_cwd", "endpoint", "harness", "image", "engine", "backend",
                   "protocol"})
        if (f.isMember(k) &&
            (!f[k].isString() || field(f, k).empty() || visible(field(f, k), false) != field(f, k)))
            throw std::runtime_error(string(k) + " 需要不含控制字符的非空字符串");
    for (auto& name : f.getMemberNames()) {
        static const vector<string> known = {"backend",     "command",  "engine",          "image",
                                             "harness",     "endpoint", "provider",        "model",
                                             "backend_cwd", "context",  "max_tokens",      "output_bytes",
                                             "auto_send",   "protocol", "persist_sessions"};
        if (std::find(known.begin(), known.end(), name) == known.end())
            throw std::runtime_error("未知配置项 " + name);
    }
    s.auto_send = boolean(f, "auto_send", true);
    s.budget = number(f, "output_bytes", s.budget);
    s.provider = field(f, "provider", s.provider);
    s.model = field(f, "model", s.model);
    s.cwd = field(f, "backend_cwd", "/tmp");
    s.endpoint = field(f, "endpoint", "http://127.0.0.1:8080/v1");
    s.context = number(f, "context", s.context);
    s.max_tokens = number(f, "max_tokens", s.max_tokens);
    s.source = field(f, "harness");
    if (s.source.empty()) {
        const auto parent = fs::path(s.data).parent_path();
        auto harness = parent / "deepseek-harness";
        const auto nested = parent / "harness/deepseek-harness";
        if (!fs::is_regular_file(harness / "apps/cli/lib/bin.js") &&
            fs::is_regular_file(nested / "apps/cli/lib/bin.js"))
            harness = nested;
        s.source = harness;
    }
    s.image = field(f, "image", "localhost/vtepilot-dsh:local");
    s.engine = field(f, "engine", "docker");
    auto backend = field(f, "backend", "container");
    const auto protocol = field(f, "protocol", "dsh");
    s.plugin = protocol == "vtepilot/1";
    if (!s.plugin && protocol != "dsh")
        throw std::runtime_error("protocol 应为 dsh 或 vtepilot/1");
    if (backend != "stdio" && (s.plugin || f.isMember("command")))
        throw std::runtime_error("自定义协议和 command 仅用于 stdio 后端");
    if (backend == "container" || backend == "bwrap")
        s.command = {s.data + "/agents/" + backend};
    else if (backend == "stdio") {
        if (!f["command"].isArray())
            throw std::runtime_error("stdio 后端需要 command 数组");
        for (const auto& part : f["command"]) {
            if (!part.isString() || part.asString().find('\0') != string::npos)
                throw std::runtime_error("command 的每项应是字符串");
            s.command.push_back(part.asString());
        }
        if (s.command.empty() || !fs::path(s.command.front()).is_absolute())
            throw std::runtime_error("请用绝对路径指定 stdio 后端程序");
    } else
        throw std::runtime_error("backend 应为 container、bwrap 或 stdio");
    if (s.model.empty() || s.provider.empty() || s.context < 1024 ||
        (f.isMember("max_tokens") && s.max_tokens < 1) || s.max_tokens >= s.context || s.budget < 256 ||
        s.budget > 65536)
        throw std::runtime_error("请检查 model、provider、context、max_tokens 和 output_bytes");
    if (s.engine != "podman" && s.engine != "docker")
        throw std::runtime_error("engine 应为 docker 或 podman");
    if (backend != "stdio" && s.provider != "local")
        throw std::runtime_error("内置配置只使用 local 提供方");
    if (backend != "stdio") {
        s.endpoint = api_endpoint(s.endpoint);
        if (s.endpoint.starts_with("http://127.0.0.1:"))
            s.model_port = loopback_port(s.endpoint);
        else
            s.host_relay = true;
    }
    s.persist_sessions = boolean(f, "persist_sessions", true);
    if (s.interactive && backend != "stdio" && s.persist_sessions)
        s.session_dir = session_store(backend == "container" ? s.engine : backend);
    // Match pi-ai's safety reserve and the retention ratio in coach.yml.
    const int messages = s.context - s.max_tokens;
    if (backend != "stdio" && messages < min_dsh_context)
        throw std::runtime_error(
            "dsh 需要预留 4096 个 token 和压缩空间。请减小 max_tokens 或将模型服务和 context 一起调至 16384");
    if (s.image.empty() || s.image.front() == '-')
        throw std::runtime_error("无效的容器镜像名");
    return s;
}

string api_endpoint(string address) {
    address = trim(address);
    const size_t start = address.starts_with("https://") ? 8 : address.starts_with("http://") ? 7 : 0;
    if (!start || address.size() > 2048 || visible(address, false) != address ||
        address.find_first_of(" @?#\\") != string::npos)
        throw std::runtime_error("请填写 HTTP 或 HTTPS API 地址，不能含凭据、空格、查询参数或片段");
    const auto slash = address.find('/', start);
    const auto authority = address.substr(start, slash - start);
    const auto port_at = authority.find(':', authority.starts_with('[') ? authority.find(']') : 0);
    const auto host = lower(authority.substr(0, port_at));
    if (host.empty())
        throw std::runtime_error("请填写 API 主机名");
    if (host.starts_with('[')) {
        in6_addr ip{};
        if (!host.ends_with(']') || inet_pton(AF_INET6, host.substr(1, host.size() - 2).c_str(), &ip) != 1)
            throw std::runtime_error("IPv6 地址无效");
    } else if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-_") != string::npos)
        throw std::runtime_error("API 主机名无效");
    if (port_at != string::npos) {
        const string port = authority.substr(port_at + 1);
        int value = 0;
        auto [end, status] = std::from_chars(port.data(), port.data() + port.size(), value);
        if (status != std::errc{} || end != port.data() + port.size() || value < 1 || value > 65535)
            throw std::runtime_error("端口应在 1 到 65535 之间");
    }
    address.replace(start, host.size(), host == "localhost" ? "127.0.0.1" : host);
    while (address.ends_with('/'))
        address.pop_back();
    constexpr string_view route = "/chat/completions";
    if (address.ends_with(route))
        address.resize(address.size() - route.size());
    return address;
}

namespace {
bool valid_id(const string& id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == string::npos;
}

void check_text(const string& value, size_t limit, const string& label) {
    if (value.empty() || value.size() > limit || trim(value) != value || visible(value, false) != value)
        throw std::runtime_error("请检查" + label + "，不能为空、过长或含控制字符");
}

} // namespace

Services::Services(const Settings& current) : base(read_base(current)) {
    scope = base.config.empty() ? (file.path.parent_path() / "config.json").string() : base.config;
    Service first;
    first.name = "启动配置";
    first.endpoint = base.endpoint;
    first.model = base.model;
    first.context = base.context;
    first.max_tokens = base.max_tokens;
    first.auth = env("VTEPILOT_MODEL_KEY").empty() ? "none" : "env";
    first.image = base.image;
    first.harness = base.source;
    if (base.isolated())
        first.runtime = base.command.front().ends_with("/bwrap") ? "bwrap" : base.engine;
    else if (base.command.size() == 5 && base.command[3] == "vtepilot-host" &&
             base.command[2].find("/agents/distrobox") != string::npos) {
        first.runtime = "distrobox";
        first.box = base.command.back();
    }
    items.push_back(first);
    original = file.read();
    if (!original.isMember(scope))
        return;
    const auto& section = original[scope];
    if (!section.isObject() || !section["services"].isArray())
        throw std::runtime_error("模型服务设置格式无效");
    const string id = field(section, "active");
    for (const auto& row : section["services"]) {
        Service entry{field(row, "id"),      field(row, "name"),     field(row, "endpoint"),
                      field(row, "model"),   number(row, "context"), number(row, "max_tokens"),
                      field(row, "auth"),    field(row, "api_key"),  field(row, "runtime"),
                      field(row, "harness"), field(row, "box"),      field(row, "image")};
        if (!valid_id(entry.id))
            throw std::runtime_error("模型服务编号无效");
        items.push_back(entry);
        if (entry.id == id)
            active = items.size() - 1;
    }
    if (!active && !id.empty())
        throw std::runtime_error("未找到选中的模型服务");
}

Settings Services::resolve(const Service& entry) const {
    if (entry == items.front())
        return base;
    check_text(entry.name, 96, "服务名称");
    check_text(entry.model, 256, "模型 ID");
    if (entry.max_tokens < 0 || entry.context < min_dsh_context ||
        entry.max_tokens > entry.context - min_dsh_context)
        throw std::runtime_error("请为上下文预留至少 4552 个 token，可调小输出上限");
    Settings s = base;
    s.service_id = entry.id;
    s.service_name = entry.name;
    s.auto_send = false;
    s.model = entry.model;
    s.context = entry.context;
    s.max_tokens = entry.max_tokens;
    s.endpoint = api_endpoint(entry.endpoint);
    s.auth = entry.auth;
    if (entry.auth == "key") {
        s.model_key = entry.key;
        if (s.model_key.empty() && !entry.id.empty()) {
            for (const auto& saved : items)
                if (saved.id == entry.id && saved.endpoint == s.endpoint && saved.runtime == entry.runtime &&
                    saved.box == entry.box && saved.harness == entry.harness)
                    s.model_key = saved.key;
        }
        if (s.model_key.empty())
            throw std::runtime_error("请填写 API Key，更改地址或运行环境后需要重新输入");
        if (s.model_key.size() > 4096 || std::any_of(s.model_key.begin(), s.model_key.end(),
                                                     [](unsigned char c) { return c < 33 || c > 126; }))
            throw std::runtime_error("API Key 只能含可见的英文字符、数字和符号");
    } else if (entry.auth == "dsh") {
        if (s.endpoint != deepseek_api || entry.runtime.empty())
            throw std::runtime_error("dsh 密钥仅用于内置启动器和 DeepSeek 官方 API");
    } else if (entry.auth != "none" && entry.auth != "env")
        throw std::runtime_error("无效的密钥来源");
    if (entry.runtime.empty()) {
        if (base.isolated() || !items.front().runtime.empty())
            throw std::runtime_error("请选择 dsh 运行环境");
        return s;
    }
    s.plugin = false;
    s.provider = "local";
    s.model_port = 0;
    s.session_dir.clear();
    const auto& runtime = entry.runtime;
    s.host_relay = runtime != "distrobox";
    if (runtime == "bwrap" || runtime == "distrobox") {
        check_text(entry.harness, 4096, "Harness 目录");
        if (!fs::path(entry.harness).is_absolute())
            throw std::runtime_error("Harness 目录需要绝对路径");
        s.source = entry.harness;
        s.command = {s.data + "/agents/" + runtime};
        if (runtime == "distrobox") {
            check_text(entry.box, 128, "Distrobox 容器名");
            if (entry.box[0] == '-' ||
                entry.box.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != string::npos)
                throw std::runtime_error("Distrobox 容器名无效");
            s.command.push_back(entry.box);
        }
    } else if (runtime == "docker" || runtime == "podman") {
        check_text(entry.image, 512, "镜像名");
        if (entry.image.starts_with('-'))
            throw std::runtime_error("容器镜像名无效");
        s.command = {s.data + "/agents/container"};
        s.engine = runtime;
        s.image = entry.image;
    } else
        throw std::runtime_error("未知的 dsh 运行环境");
    // A changed endpoint never inherits another server's conversation store.
    if (s.host_relay && s.interactive && s.persist_sessions && valid_id(s.service_id))
        s.session_dir = session_store(runtime + "-" + s.service_id);
    return s;
}

Service Services::draft(size_t index) const {
    Service entry = items.at(index);
    entry.key.clear();
    return entry;
}

Service Services::create(const string& preset) const {
    Service entry = draft(active);
    entry.id.clear();
    entry.name = preset;
    entry.auth = "none";
    entry.endpoint.clear();
    entry.model.clear();
    entry.context = 16384;
    entry.max_tokens = 0;
    if (base.config.empty() && !active &&
        fs::is_regular_file(fs::path(entry.harness) / "apps/cli/lib/bin.js"))
        entry.runtime = "bwrap";
    if (preset == "DeepSeek") {
        entry.endpoint = deepseek_api;
        entry.model = "deepseek-flash";
        entry.auth = "dsh";
        if (entry.runtime.empty())
            entry.runtime = "docker";
    } else if (preset == "Unsloth") {
        entry.endpoint = "http://127.0.0.1:8888/v1";
        entry.auth = "key";
    } else if (preset == "FLM") {
        entry.endpoint = "http://127.0.0.1:52625/v1";
        entry.model = "minicpm5:15b-a2.5b";
    }
    return entry;
}

Settings Services::probe(Service entry) const {
    if (entry.runtime.empty())
        throw std::runtime_error("自定义启动器不支持读取模型，请手动填写模型 ID");
    entry.model = "probe";
    entry.name = "probe";
    entry.context = std::max(entry.context, min_dsh_context);
    entry.max_tokens = 0;
    auto s = resolve(entry);
    s.session_dir.clear();
    s.probe = true;
    return s;
}

void Services::select(size_t index, Service entry) {
    if (index > items.size())
        throw std::runtime_error("服务不存在");
    if (!index && entry == items.front()) {
        active = 0;
        return;
    }
    entry.endpoint = api_endpoint(entry.endpoint);
    if (entry.auth != "key")
        entry.key.clear();
    entry.key = resolve(entry).model_key;
    const bool append = !index || index == items.size();
    for (size_t i = 0; i < items.size(); ++i)
        if ((append || i != index) && entry.name == items[i].name)
            throw std::runtime_error("服务名称已存在，请换一个名称");
    if (append || items[index].endpoint != entry.endpoint || items[index].runtime != entry.runtime ||
        items[index].box != entry.box)
        entry.id = random_id();
    else
        entry.id = items[index].id;
    if (append)
        items.push_back(entry);
    else
        items[index] = entry;
    active = append ? items.size() - 1 : index;
}

void Services::save() {
    J data = original;
    auto& section = data[scope];
    section["active"] = items.at(active).id;
    auto& rows = section["services"] = J(Json::arrayValue);
    for (size_t i = 1; i < items.size(); ++i) {
        const auto& e = items[i];
        J row;
        row["id"] = e.id;
        row["name"] = e.name;
        row["endpoint"] = e.endpoint;
        row["model"] = e.model;
        row["context"] = e.context;
        row["max_tokens"] = e.max_tokens;
        row["auth"] = e.auth;
        if (e.auth == "key")
            row["api_key"] = e.key;
        row["runtime"] = e.runtime;
        row["harness"] = e.harness;
        row["box"] = e.box;
        row["image"] = e.image;
        rows.append(row);
    }
    file.write(original, data);
    original = std::move(data);
}

void configure(Settings& s, bool interactive) {
    s.interactive = interactive;
    Services book(s);
    s = book.resolve(book.items[book.active]);
}
} // namespace vtepilot
