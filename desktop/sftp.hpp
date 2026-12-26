#pragma once
#include "files.hpp"
#include <cstring>
#include <unordered_set>

namespace vtepilot::ui {
struct RemoteEntry {
    string name;
    uint64_t size = 0;
    uint32_t mode = 0, modified = 0;

    bool directory() const { return S_ISDIR(mode); }

    bool regular() const { return S_ISREG(mode); }

    bool link() const { return S_ISLNK(mode); }
};

struct RemoteDirectory {
    string path;
    vector<RemoteEntry> entries;
};

inline bool remote_name(const string& name) {
    return !name.empty() && name != "." && name != ".." && name.size() <= 4096 &&
           name.find('/') == string::npos && visible(name, false) == name;
}

struct FileRequest {
    enum Operation { list, mkdir, rename, remove, rmdir };

    Operation op;
    string path, name = {}, target = {};
};

// OpenSSH speaks SFTP v3 on the subsystem's stdin/stdout. Keep each operation
// on its own channel. No shell, glob expansion or parsing formatted ls output.
class Sftp {
    enum Type : unsigned char {
        init = 1,
        version = 2,
        close_handle = 4,
        opendir = 11,
        readdir = 12,
        remove = 13,
        mkdir = 14,
        rmdir = 15,
        realpath = 16,
        rename = 18,
        status = 101,
        handle = 102,
        names = 104
    };

    GSubprocess* process;
    GCancellable* cancel;
    uint32_t sequence = 0;
    size_t remaining = 16 * 1024 * 1024;
    string packet;
    size_t pos = 0;

    static void require(bool valid) {
        if (!valid)
            throw std::runtime_error("SFTP 响应格式无效");
    }

    static string integer(uint32_t n) {
        const auto value = GUINT32_TO_BE(n);
        return string(reinterpret_cast<const char*>(&value), sizeof value);
    }

    static string field(const string& s) { return integer(s.size()) + s; }

    void read_bytes(size_t n) {
        require(n && n <= 256 * 1024);
        if (n > remaining)
            throw std::runtime_error("目录数据过大，请进入子目录查看");
        remaining -= n;
        packet.resize(n);
        pos = 0;
        gsize count = 0;
        if (!g_input_stream_read_all(g_subprocess_get_stdout_pipe(process), packet.data(), n, &count, cancel,
                                     nullptr) ||
            count != n)
            throw std::runtime_error("无法读取 SFTP 响应，请检查 SSH 连接和服务器的 SFTP 支持");
    }

    uint32_t number() {
        require(packet.size() - pos >= 4);
        uint32_t n;
        std::memcpy(&n, packet.data() + pos, 4);
        pos += 4;
        return GUINT32_FROM_BE(n);
    }

    string text() {
        const auto n = number();
        require(n <= packet.size() - pos);
        pos += n;
        return packet.substr(pos - n, n);
    }

    // At most one outstanding request. Only READDIR may finish with SSH_FX_EOF.
    bool exchange(Type type, const string& payload, Type expected = status) {
        const auto id = type == init ? 3u : ++sequence;
        const auto request = field(string(1, char(type)) + integer(id) + payload);
        if (!g_output_stream_write_all(g_subprocess_get_stdin_pipe(process), request.data(), request.size(),
                                       nullptr, cancel, nullptr))
            throw std::runtime_error("SSH 连接已断开");
        read_bytes(4);
        read_bytes(number());
        const auto reply = static_cast<unsigned char>(packet[pos++]);
        require(number() == id);
        if (reply != status) {
            require(reply == expected);
            return true;
        }
        const auto code = number();
        if (code == 1 && type == readdir)
            return false;
        if (code == 0 && expected == status)
            return true;
        if (code == 2)
            throw std::runtime_error("远程文件或目录不存在");
        if (code == 3)
            throw std::runtime_error("没有访问权限");
        if (code == 8)
            throw std::runtime_error("服务器不支持该操作");
        if (type == rmdir)
            throw std::runtime_error("无法删除目录，请确认目录为空且有权限");
        if (type == mkdir || type == rename)
            throw std::runtime_error("操作失败，请检查同名文件和目录权限");
        throw std::runtime_error("SFTP 操作失败，请检查路径与权限");
    }

    RemoteEntry entry() {
        RemoteEntry item{text()};
        text(); // Ignore the server-formatted longname.
        const auto flags = number();
        require(!(flags & ~0x8000000fu));
        if (flags & 1) {
            item.size = uint64_t(number()) << 32;
            item.size |= number();
        }
        if (flags & 2) {
            number(); // uid
            number(); // gid
        }
        if (flags & 4)
            item.mode = number();
        if (flags & 8) {
            number(); // atime
            item.modified = number();
        }
        if (flags & 0x80000000u)
            for (auto n = number(); n; --n) {
                text();
                text();
            }
        return item;
    }

    RemoteDirectory read_directory(const string& path) {
        exchange(realpath, field(path), names);
        require(number() == 1);
        RemoteDirectory result;
        result.path = entry().name;
        require(result.path.starts_with('/') && result.path.size() <= 4096 &&
                visible(result.path, false) == result.path && pos == packet.size());
        exchange(opendir, field(result.path), handle);
        auto token = text();
        require(token.size() <= 256 && pos == packet.size());
        std::unordered_set<string> seen;
        while (exchange(readdir, field(token), names)) {
            const auto count = number();
            require(count > 0);
            for (uint32_t i = 0; i < count; ++i) {
                auto item = entry();
                if (item.name == "." || item.name == "..")
                    continue;
                require(!item.name.empty() && item.name.size() <= 4096 &&
                        item.name.find('/') == string::npos && item.name.find('\0') == string::npos &&
                        seen.insert(item.name).second);
                if (result.entries.size() >= 50000)
                    throw std::runtime_error("目录超过 5 万项，请进入子目录查看");
                result.entries.push_back(std::move(item));
            }
            require(pos == packet.size());
        }
        exchange(close_handle, field(token));
        std::sort(result.entries.begin(), result.entries.end(), [](const auto& a, const auto& b) {
            return a.directory() != b.directory() ? a.directory() : a.name < b.name;
        });
        return result;
    }

public:
    Sftp(GSubprocess* proc, GCancellable* stop) : process(proc), cancel(stop) {}

    RemoteDirectory run(const FileRequest& req) {
        if (req.path.empty() || req.path.size() > 4096 || visible(req.path, false) != req.path)
            throw std::runtime_error("远程目录无效");
        exchange(init, {}, version);
        if (req.op == FileRequest::list)
            return read_directory(req.path);
        if (!req.path.starts_with('/') || !remote_name(req.name) ||
            (req.op == FileRequest::rename && !remote_name(req.target)))
            throw std::runtime_error("请输入单个名称，不能包含斜杠或控制字符");
        const auto source = field(fs::path(req.path) / req.name);
        switch (req.op) {
        case FileRequest::mkdir:
            exchange(mkdir, source + integer(0));
            break;
        case FileRequest::rename:
            // Standard v3 RENAME rejects existing destinations.
            exchange(rename, source + field(fs::path(req.path) / req.target));
            break;
        case FileRequest::remove:
            exchange(remove, source);
            break;
        case FileRequest::rmdir:
            exchange(rmdir, source);
            break;
        case FileRequest::list:
            break;
        }
        return {};
    }
};

using FileReply = std::function<void(RemoteDirectory, const string&)>;

inline void request_files(const string& host, const string& control, FileRequest request,
                          GCancellable* cancel, FileReply reply) {
    struct Query {
        string host, control;
        FileRequest request;
        FileReply reply;
        guint timeout;
        RemoteDirectory result;
        string error;
    };

    auto timer = g_timeout_add_seconds(
        30,
        [](gpointer data) -> gboolean {
            g_cancellable_cancel(G_CANCELLABLE(data));
            return G_SOURCE_CONTINUE;
        },
        cancel);
    g_autoptr(GTask) task = g_task_new(
        nullptr, cancel,
        [](GObject*, GAsyncResult* response, gpointer) {
            auto* current = G_TASK(response);
            auto& q = *static_cast<Query*>(g_task_get_task_data(current));
            g_source_remove(q.timeout);
            if (g_cancellable_is_cancelled(g_task_get_cancellable(current)))
                q.error = "SFTP 操作超时，请刷新目录确认结果";
            q.reply(std::move(q.result), q.error);
        },
        nullptr);
    g_task_set_task_data(task, new Query{host, control, std::move(request), std::move(reply), timer, {}, {}},
                         [](gpointer data) { delete static_cast<Query*>(data); });
    g_task_run_in_thread(task, [](GTask* current, gpointer, gpointer data, GCancellable* stop) {
        auto& q = *static_cast<Query*>(data);
        g_autoptr(GSubprocess) proc = nullptr;
        try {
            constexpr auto flags =
                GSubprocessFlags(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                 G_SUBPROCESS_FLAGS_STDERR_SILENCE);
            proc = file_process(sftp_command(q.host, q.control), flags);
            if (!proc)
                throw std::runtime_error("无法启动 ssh，请检查 OpenSSH");
            q.result = Sftp(proc, stop).run(q.request);
            g_output_stream_close(g_subprocess_get_stdin_pipe(proc), nullptr, nullptr);
            if (!g_subprocess_wait(proc, stop, nullptr))
                g_subprocess_force_exit(proc);
        } catch (const std::exception& e) {
            if (proc)
                g_subprocess_force_exit(proc);
            q.error = e.what();
        }
        g_task_return_boolean(current, true);
    });
}
} // namespace vtepilot::ui
