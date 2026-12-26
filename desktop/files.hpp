#pragma once
#include "paths.hpp"
#include "ssh.hpp"
#include "widgets.hpp"
#include <sys/resource.h>
#include <sys/stat.h>

namespace vtepilot::ui {
inline constexpr auto preview_limit = 32 * 1024 * 1024;
using Notice = std::function<void(const string&)>;

inline GSubprocess* file_process(const vector<string>& args, GSubprocessFlags flags, bool preview = false) {
    vector<const char*> argv;
    for (const auto& arg : args)
        argv.push_back(arg.c_str());
    argv.push_back(nullptr);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(flags);
    for (auto* key : {"VTEPILOT_MODEL_KEY", "VTEPILOT_SEARCH_KEY", "VTEPILOT_SEARCH_TOKEN"})
        g_subprocess_launcher_unsetenv(launcher, key);
    if (preview)
        g_subprocess_launcher_set_child_setup(
            launcher,
            [](gpointer) {
                rlimit limit{preview_limit, preview_limit};
                if (setrlimit(RLIMIT_FSIZE, &limit))
                    _exit(1);
            },
            nullptr, nullptr);
    return g_subprocess_launcher_spawnv(launcher, argv.data(), nullptr);
}

// Use the same native move gesture as the main titlebar. Keep the close
// action available even when the desktop provides no window decorations.
inline GtkWindow* file_window(GtkWindow* parent, Widget header) {
    auto* window = GTK_WINDOW(gtk_window_new());
    g_object_bind_property(parent, "css-classes", window, "css-classes", G_BINDING_SYNC_CREATE);
    gtk_window_set_transient_for(window, parent);
    gtk_window_set_destroy_with_parent(window, true);
    auto* handle = gtk_window_handle_new();
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), header);
    gtk_window_set_titlebar(window, handle);
    return window;
}

inline Widget close_button(GtkWindow* window) {
    auto* close = button(
        nullptr, "window-close-symbolic", "关闭窗口", [window] { gtk_window_close(window); }, "file-close");
    gtk_accessible_update_property(GTK_ACCESSIBLE(close), GTK_ACCESSIBLE_PROPERTY_LABEL, "关闭窗口", -1);
    gtk_widget_set_size_request(close, 44, 44);
    return close;
}

// Each file chooser and transfer keeps the original connection, even if the
// active terminal changes. A download is only published after scp succeeds.
struct Transfer {
    enum Mode { upload, download, preview };

    Mode mode;
    string host, control, remote;
    Notice notify;
    string local, temporary;
    GWeakRef page;
    // Both the terminal shortcuts and file windows run on the GTK main thread.
    inline static Transfer* active = nullptr;
    std::function<bool(const string&)> upload_allowed;
    std::function<void(GtkWindow*, const Transfer&)> preview_ready;
    std::function<void(bool)> finished;
    bool success = false;

    Transfer(Mode m, Widget terminal, string dest, string socket, string path, Notice message)
        : mode(m), host(std::move(dest)), control(std::move(socket)), remote(std::move(path)),
          notify(std::move(message)) {
        g_weak_ref_init(&page, terminal);
    }

    ~Transfer() {
        g_weak_ref_clear(&page);
        if (!temporary.empty())
            unlink(temporary.c_str());
        if (active == this)
            active = nullptr;
        if (finished)
            finished(success);
    }

    bool acquire() {
        if (active && active != this) {
            notify("已有文件正在传输，请稍后再试");
            return false;
        }
        active = this;
        return true;
    }

    GtkWindow* window() {
        g_autoptr(GtkWidget) widget = GTK_WIDGET(g_weak_ref_get(&page));
        if (!widget || !gtk_widget_get_root(widget))
            return nullptr;
        return GTK_WINDOW(gtk_widget_get_root(widget));
    }

    using Job = std::unique_ptr<Transfer>;

    static void finish(GObject* proc, GAsyncResult* result, gpointer data) {
        Job job(static_cast<Transfer*>(data));
        g_autofree char* error = nullptr;
        const bool copied =
            g_subprocess_communicate_utf8_finish(G_SUBPROCESS(proc), result, nullptr, &error, nullptr) &&
            g_subprocess_get_successful(G_SUBPROCESS(proc));
        auto* parent = job->window();
        if (!parent)
            return;
        if (!copied)
            return job->notify("SCP 失败 · " + (error && *error ? crop(visible(trim(error), false), 160)
                                                                : "请检查连接、文件大小与权限"));
        if (job->mode == preview) {
            job->notify("");
            return job->preview_ready(parent, *job);
        }
        if (job->mode == download && rename(job->temporary.c_str(), job->local.c_str()))
            return job->notify("无法保存下载的文件");
        job->success = true;
        job->temporary.clear();
        job->notify(job->mode == upload ? "已上传到 " + job->host + ":" + job->remote
                                        : "已下载到 " + job->local);
    }

    static void start(Job job) {
        if (!job->window() || !job->acquire())
            return;
        try {
            if (job->mode != upload) {
                const fs::path directory =
                    job->mode == preview ? fs::path(g_get_tmp_dir()) : fs::path(job->local).parent_path();
                string name = directory / ".vtepilot-XXXXXX";
                Fd fd(mkstemp(name.data()));
                if (!fd)
                    return job->notify("无法创建临时文件");
                job->temporary = name;
            }
            auto args = scp_command(job->host, job->control, job->remote,
                                    job->mode == upload ? job->local : job->temporary, job->mode == upload);
            g_autoptr(GSubprocess) proc =
                file_process(args, G_SUBPROCESS_FLAGS_STDERR_PIPE, job->mode == preview);
            if (!proc)
                return job->notify("无法启动 scp，请检查 OpenSSH");
            job->notify("SCP 传输中 · " + job->host);
            g_subprocess_communicate_utf8_async(proc, nullptr, nullptr, finish, job.release());
        } catch (const std::exception& e) {
            job->notify(e.what());
        }
    }

    static void select_file(Job job, GFile* file) {
        auto* parent = job->window();
        if (!file || !parent)
            return;
        g_autofree char* local = g_file_get_path(file);
        if (!local)
            return job->notify("请选择本机文件");
        job->local = local;
        if (job->mode == download)
            return start(std::move(job));
        if (!g_file_test(local, G_FILE_TEST_IS_REGULAR))
            return job->notify("只支持上传单个文件");
        const auto name = fs::path(local).filename();
        job->remote = fs::path(job->remote) / name;
        if (!scp_path(job->remote))
            return job->notify("远程路径不能包含通配符或控制字符");
        if (job->upload_allowed && !job->upload_allowed(name))
            return job->notify("同名目标不是普通文件，请先检查远程目录");
        g_autoptr(GtkAlertDialog) confirm = gtk_alert_dialog_new("上传文件到 %s？", job->host.c_str());
        gtk_alert_dialog_set_detail(confirm, (job->remote + "\n同名文件将被覆盖。").c_str());
        const char* actions[] = {"取消", "上传", nullptr};
        gtk_alert_dialog_set_buttons(confirm, actions);
        gtk_alert_dialog_set_cancel_button(confirm, 0);
        gtk_alert_dialog_set_default_button(confirm, 0);
        gtk_alert_dialog_choose(
            confirm, parent, nullptr,
            [](GObject* obj, GAsyncResult* res, gpointer raw) {
                Job item(static_cast<Transfer*>(raw));
                if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(obj), res, nullptr) == 1)
                    start(std::move(item));
            },
            job.release());
    }

    static void selected(GObject* object, GAsyncResult* result, gpointer data) {
        Job job(static_cast<Transfer*>(data));
        auto* dialog = GTK_FILE_DIALOG(object);
        g_autoptr(GFile) file = job->mode == upload ? gtk_file_dialog_open_finish(dialog, result, nullptr)
                                                    : gtk_file_dialog_save_finish(dialog, result, nullptr);
        select_file(std::move(job), file);
    }

    static void choose(Job job, GFile* dropped = nullptr) {
        auto* parent = job->window();
        if (!parent || !job->acquire())
            return;
        if (job->mode == preview)
            return start(std::move(job));
        if (dropped)
            return select_file(std::move(job), dropped);
        g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
        if (job->mode == upload) {
            gtk_file_dialog_set_title(dialog, ("上传到 " + job->host + ":" + job->remote).c_str());
            gtk_file_dialog_open(dialog, parent, nullptr, selected, job.release());
        } else {
            gtk_file_dialog_set_title(dialog, ("从 " + job->host + " 下载").c_str());
            gtk_file_dialog_set_initial_name(dialog, fs::path(job->remote).filename().c_str());
            gtk_file_dialog_save(dialog, parent, nullptr, selected, job.release());
        }
    }
};
} // namespace vtepilot::ui
