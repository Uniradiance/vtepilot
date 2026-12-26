#pragma once
#include "picture.hpp"

namespace vtepilot::ui {
// GtkColumnView recycles its cells. Keep the original name with its metadata,
// never reconstruct a remote path from the label displayed in a cell.
inline const RemoteEntry& remote_item(gpointer item) {
    return *static_cast<RemoteEntry*>(g_object_get_data(G_OBJECT(item), "remote-entry"));
}

inline string remote_detail(const RemoteEntry& item, unsigned col) {
    if (col == 1 && item.regular()) {
        g_autofree char* size = g_format_size(item.size);
        return size;
    }
    if (col == 2 && item.modified) {
        g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(item.modified);
        g_autofree char* value = g_date_time_format(time, "%Y-%m-%d %H:%M");
        return value;
    }
    if (col == 3 && item.mode) {
        char mode[6];
        g_snprintf(mode, sizeof mode, "%04o", item.mode & 07777);
        return mode;
    }
    return "—";
}

inline void file_column(GtkColumnView* view, const char* title, unsigned col) {
    auto* factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup",
                     G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* cell, gpointer data) {
                         auto* value = limit(label("", data ? "file-detail" : "file-name"));
                         if (data)
                             gtk_list_item_set_child(cell, value);
                         else {
                             auto* line = row(9);
                             add(line, gtk_image_new());
                             add(line, grow(value));
                             gtk_list_item_set_child(cell, line);
                         }
                         g_object_set_data(G_OBJECT(gtk_list_item_get_child(cell)), "file-cell", cell);
                     }),
                     GUINT_TO_POINTER(col));
    g_signal_connect(factory, "bind",
                     G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* cell, gpointer data) {
                         const auto& file = remote_item(gtk_list_item_get_item(cell));
                         auto* child = gtk_list_item_get_child(cell);
                         if (data)
                             return set(child, remote_detail(file, GPOINTER_TO_UINT(data)));
                         const auto* symbol = file.directory()        ? "folder-symbolic"
                                              : file.link()           ? "insert-link-symbolic"
                                              : image_path(file.name) ? "image-x-generic-symbolic"
                                                                      : "text-x-generic-symbolic";
                         auto* image = gtk_widget_get_first_child(child);
                         gtk_image_set_from_icon_name(GTK_IMAGE(image), symbol);
                         if (file.directory())
                             style(image, "term-icon");
                         else
                             gtk_widget_remove_css_class(image, "term-icon");
                         const auto name = visible(file.name, false);
                         set(gtk_widget_get_last_child(child), name);
                         gtk_widget_set_tooltip_text(child, name.c_str());
                     }),
                     GUINT_TO_POINTER(col));
    g_autoptr(GtkColumnViewColumn) column = gtk_column_view_column_new(title, factory);
    gtk_column_view_column_set_expand(column, col == 0);
    gtk_column_view_column_set_resizable(column, true);
    gtk_column_view_column_set_fixed_width(column, col == 0 ? 180 : col == 1 ? 100 : col == 2 ? 164 : 80);
    gtk_column_view_append_column(view, column);
}

class RemoteFiles : public std::enable_shared_from_this<RemoteFiles> {
    GtkWindow* window;
    Widget body, nav, bar, pane, path, up, hidden, follow, status, count, empty, spinner, prompt;
    Widget upload, download, preview, create, rename, remove, copy, insert;
    GListStore* items;
    GtkCustomFilter* filter;
    GtkSingleSelection* selection;
    GtkColumnView* view;
    string host, control, directory, terminal_dir;
    std::function<bool(const string&)> fill;
    GCancellable* pending = nullptr;
    bool transferring = false, closed = false;

    bool busy() const { return closed || pending || transferring || gtk_widget_get_visible(prompt); }

    const RemoteEntry* selected() const {
        auto* obj = gtk_single_selection_get_selected_item(selection);
        return obj ? &remote_item(obj) : nullptr;
    }

    string full_path(const RemoteEntry& file) const { return fs::path(directory) / file.name; }

    void report(const string& message, bool warning = false) {
        set(status, message);
        gtk_widget_set_tooltip_text(status, message.c_str());
        if (warning)
            style(status, "warning");
        else
            gtk_widget_remove_css_class(status, "warning");
    }

    void update_actions() {
        const auto* file = selected();
        const bool usable = file && remote_name(file->name);
        const bool can_download = usable && file->regular() && scp_path(full_path(*file));
        gtk_widget_set_sensitive(up, !directory.empty() && directory != "/");
        gtk_widget_set_sensitive(create, !directory.empty());
        gtk_widget_set_sensitive(upload, scp_path(directory));
        gtk_widget_set_sensitive(download, can_download);
        gtk_widget_set_sensitive(preview, can_download && image_path(file->name));
        for (auto* w : {copy, rename, remove})
            gtk_widget_set_sensitive(w, usable);
        gtk_widget_set_sensitive(insert, usable && bool(fill));
        if (!busy() && file) {
            if (!usable)
                report("文件名包含不可显示的字符，请在 SSH 终端操作", true);
            else if (file->regular() && !can_download)
                report("路径含通配符，无法通过 SCP 传输", true);
            else if (file->link())
                report("符号链接 · 重命名和删除只作用于链接本身");
            else
                report(file->name);
        }
    }

    void update_busy() {
        for (auto* w : {nav, bar, pane, follow})
            gtk_widget_set_sensitive(w, !busy());
        gtk_widget_set_visible(spinner, pending || transferring);
        gtk_spinner_set_spinning(GTK_SPINNER(spinner), pending || transferring);
    }

    void update_count() {
        const auto n = g_list_model_get_n_items(G_LIST_MODEL(selection));
        const auto total = g_list_model_get_n_items(G_LIST_MODEL(items));
        set(count,
            std::to_string(n) + " 项" + (total > n ? " · 已隐藏 " + std::to_string(total - n) + " 项" : ""));
        set(empty, total ? "此目录只有隐藏文件" : "目录为空");
        gtk_widget_set_visible(empty, !n && !directory.empty());
    }

    void show_directory(RemoteDirectory result) {
        directory = std::move(result.path);
        gtk_editable_set_text(GTK_EDITABLE(path), directory.c_str());
        gtk_single_selection_set_selected(selection, GTK_INVALID_LIST_POSITION);
        vector<gpointer> rows;
        rows.reserve(result.entries.size());
        for (auto& file : result.entries) {
            auto* obj = g_object_new(G_TYPE_OBJECT, nullptr);
            g_object_set_data_full(G_OBJECT(obj), "remote-entry", new RemoteEntry(std::move(file)),
                                   [](gpointer data) { delete static_cast<RemoteEntry*>(data); });
            rows.push_back(obj);
        }
        g_list_store_splice(items, 0, g_list_model_get_n_items(G_LIST_MODEL(items)), rows.data(),
                            rows.size());
        for (auto* obj : rows)
            g_object_unref(obj);
        update_count();
        update_actions();
    }

    void request(FileRequest req, string success = {}) {
        if (busy())
            return;
        const bool listing = req.op == FileRequest::list;
        pending = g_cancellable_new();
        update_busy();
        report(listing ? "正在读取目录…" : "正在操作…");
        request_files(host, control, std::move(req), pending,
                      [weak = weak_from_this(), listing, success = std::move(success)](RemoteDirectory result,
                                                                                       const string& error) {
                          auto self = weak.lock();
                          if (!self || self->closed)
                              return;
                          g_clear_object(&self->pending);
                          self->update_busy();
                          if (!error.empty()) {
                              if (!self->directory.empty())
                                  gtk_editable_set_text(GTK_EDITABLE(self->path), self->directory.c_str());
                              return self->report(
                                  success.empty() || !listing ? error : success + "，刷新失败 · " + error,
                                  true);
                          }
                          if (!listing) {
                              self->show_directory({self->directory, {}});
                              return self->request({FileRequest::list, self->directory}, success);
                          }
                          self->show_directory(std::move(result));
                          self->report(success);
                      });
    }

    void navigate(string where) {
        if (where.empty() || busy())
            return;
        if (where == "~" || where.starts_with("~/"))
            where.replace(0, 1, ".");
        else if (!where.starts_with('/') && !directory.empty())
            where = fs::path(directory) / where;
        request({FileRequest::list, where});
    }

    void transfer(Transfer::Mode mode, GFile* drop = nullptr) {
        if (busy() || directory.empty())
            return;
        const auto* file = selected();
        if (mode != Transfer::upload) {
            if (!file || !file->regular() || !scp_path(full_path(*file)))
                return;
            if (mode == Transfer::preview && file->size > preview_limit)
                return report("图片超过 32 MiB，无法预览", true);
        }
        transferring = true;
        update_busy();
        report("");
        auto job = std::make_unique<Transfer>(mode, body, host, control,
                                              mode == Transfer::upload ? directory : full_path(*file),
                                              [weak = weak_from_this()](const string& message) {
                                                  if (auto self = weak.lock(); self && !self->closed)
                                                      self->report(message);
                                              });
        // scp would interpret an existing directory as a second destination
        // component and could follow a link. Include hidden entries here.
        job->upload_allowed = [weak = weak_from_this()](const string& name) {
            auto self = weak.lock();
            if (!self || self->closed)
                return false;
            auto* model = G_LIST_MODEL(self->items);
            for (guint i = 0; i < g_list_model_get_n_items(model); ++i) {
                g_autoptr(GObject) obj = G_OBJECT(g_list_model_get_item(model, i));
                const auto& item = remote_item(obj);
                if (item.name == name)
                    return item.regular();
            }
            return true;
        };
        job->finished = [weak = weak_from_this(), mode](bool success) {
            if (auto self = weak.lock(); self && !self->closed) {
                self->transferring = false;
                self->update_busy();
                if (success && mode == Transfer::upload)
                    self->request({FileRequest::list, self->directory}, "上传完成");
            }
        };
        if (mode == Transfer::preview) {
            // Snapshot the visible order before the browser can change directories.
            vector<string> names;
            auto* model = G_LIST_MODEL(selection);
            for (guint i = 0; i < g_list_model_get_n_items(model); ++i) {
                g_autoptr(GObject) obj = G_OBJECT(g_list_model_get_item(model, i));
                const auto& item = remote_item(obj);
                if (previewable(item))
                    names.push_back(item.name);
            }
            return PicturePreview::remote(std::move(job), std::move(names));
        }
        Transfer::choose(std::move(job), drop);
    }

    void activate(guint position) {
        if (busy())
            return;
        gtk_single_selection_set_selected(selection, position);
        auto* file = selected();
        if (!file || !remote_name(file->name))
            return;
        if (file->directory() || file->link())
            navigate(full_path(*file));
        else if (file->regular() && image_path(file->name))
            transfer(Transfer::preview);
        else if (file->regular())
            transfer(Transfer::download);
    }

    void dismiss() {
        gtk_widget_set_visible(prompt, false);
        clear(prompt);
        report("");
        update_busy();
        gtk_widget_grab_focus(GTK_WIDGET(view));
    }

    void ask(FileRequest::Operation op) {
        if (busy() || directory.empty())
            return;
        const auto* file = selected();
        const bool creating = op == FileRequest::mkdir;
        const bool deleting = op == FileRequest::remove;
        if (!creating && (!file || !remote_name(file->name)))
            return;
        if (deleting && file->directory())
            op = FileRequest::rmdir;
        const auto original = creating ? string{} : file->name;
        const auto target = creating ? directory : full_path(*file);
        auto* summary = label(host + " · " + target, "option-name");
        gtk_label_set_wrap(GTK_LABEL(summary), true);
        gtk_label_set_wrap_mode(GTK_LABEL(summary), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_max_width_chars(GTK_LABEL(summary), 62);
        add(prompt, scroll(summary, 0, 96));
        if (deleting)
            add(prompt, label(file->directory() ? "仅可删除空目录，删除后无法撤销。"
                              : file->link()    ? "仅删除符号链接，删除后无法撤销。"
                                                : "删除文件后无法撤销。",
                              "warning"));
        auto* line = add(prompt, row());
        Widget entry = nullptr;
        if (!deleting) {
            entry = add(line, grow(gtk_entry_new()));
            gtk_entry_set_placeholder_text(GTK_ENTRY(entry), creating ? "新目录名称" : "新名称");
            gtk_editable_set_text(GTK_EDITABLE(entry), original.c_str());
        } else
            gtk_widget_set_halign(line, GTK_ALIGN_END);
        auto* cancel = add(line, button("取消", nullptr, nullptr, [this] { dismiss(); }));
        auto submit = [this, op, entry, creating, deleting, original] {
            const string value = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
            if (entry && !remote_name(value)) {
                gtk_widget_grab_focus(entry);
                return report("请输入单个名称，不能使用 .、..、斜杠或控制字符", true);
            }
            if (entry && value == original)
                return dismiss();
            dismiss();
            request({op, directory, creating ? value : original, value}, creating   ? "已创建目录"
                                                                         : deleting ? "已删除"
                                                                                    : "已重命名");
        };
        add(line, button(deleting   ? "确认删除"
                         : creating ? "创建目录"
                                    : "重命名",
                         nullptr, nullptr, submit, deleting ? "destructive-action" : "primary"));
        if (entry)
            on_action(entry, "activate", submit);
        gtk_widget_set_visible(prompt, true);
        update_busy();
        report("");
        gtk_widget_grab_focus(entry ? entry : cancel);
        if (entry)
            gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
    }

    void context_menu(double x, double y) {
        if (busy())
            return;
        auto* source = GTK_WIDGET(view);
        auto* child = gtk_widget_pick(source, x, y, GTK_PICK_DEFAULT);
        while (child && child != source && !g_object_get_data(G_OBJECT(child), "file-cell"))
            child = gtk_widget_get_parent(child);
        if (!child || child == source)
            return;
        auto* cell = GTK_LIST_ITEM(g_object_get_data(G_OBJECT(child), "file-cell"));
        const auto pos = gtk_list_item_get_position(cell);
        gtk_single_selection_set_selected(selection, pos);
        const auto* file = selected();
        if (!file || !remote_name(file->name))
            return;
        graphene_point_t point{float(x), float(y)}, anchor;
        if (!gtk_widget_compute_point(source, body, &point, &anchor))
            return;
        auto* popup = gtk_popover_new();
        gtk_widget_set_parent(popup, body);
        auto* actions = column(2, "choices");
        gtk_popover_set_child(GTK_POPOVER(popup), actions);
        auto option = [&](const char* title, const char* symbol, Widget target) {
            if (target && !gtk_widget_is_sensitive(target))
                return;
            auto run = [this, popup, target, pos, path_at_click = full_path(*file)] {
                gtk_popover_popdown(GTK_POPOVER(popup));
                if (busy() || !selected() || full_path(*selected()) != path_at_click)
                    return;
                if (target)
                    g_signal_emit_by_name(target, "clicked");
                else
                    activate(pos);
            };
            add(actions, button(title, symbol, nullptr, run, target == remove ? "remove" : "flat"));
        };
        if (file->directory() || file->link())
            option("打开目录", "folder-symbolic", nullptr);
        option("预览图片", "image-x-generic-symbolic", preview);
        option("下载", "go-bottom-symbolic", download);
        option("复制路径", "edit-copy-symbolic", copy);
        option("填入终端", "utilities-terminal-symbolic", insert);
        option("重命名", "document-edit-symbolic", rename);
        option("删除", "user-trash-symbolic", remove);
        GdkRectangle rect{int(anchor.x), int(anchor.y), 1, 1};
        gtk_popover_set_pointing_to(GTK_POPOVER(popup), &rect);
        gtk_popover_set_has_arrow(GTK_POPOVER(popup), false);
        on_action(popup, "closed", [popup] { gtk_widget_unparent(popup); });
        gtk_popover_popup(GTK_POPOVER(popup));
    }

    void build_list() {
        items = g_list_store_new(G_TYPE_OBJECT);
        filter = gtk_custom_filter_new(
            [](gpointer item, gpointer data) -> gboolean {
                return gtk_check_button_get_active(GTK_CHECK_BUTTON(data)) ||
                       !remote_item(item).name.starts_with('.');
            },
            hidden, nullptr);
        auto* filtered = gtk_filter_list_model_new(G_LIST_MODEL(items), GTK_FILTER(filter));
        selection = gtk_single_selection_new(G_LIST_MODEL(filtered));
        gtk_single_selection_set_autoselect(selection, false);
        gtk_single_selection_set_can_unselect(selection, true);
        view = GTK_COLUMN_VIEW(gtk_column_view_new(GTK_SELECTION_MODEL(selection)));
        file_column(view, "名称", 0);
        file_column(view, "大小", 1);
        file_column(view, "修改时间", 2);
        file_column(view, "权限", 3);
        pane = add(body, style(gtk_overlay_new(), "file-pane"));
        auto* scroller = gtk_scrolled_window_new();
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(view));
        gtk_overlay_set_child(GTK_OVERLAY(pane), scroller);
        gtk_widget_set_vexpand(pane, true);
        empty = label("", "muted");
        gtk_widget_set_halign(empty, GTK_ALIGN_CENTER);
        gtk_widget_set_can_target(empty, false);
        gtk_overlay_add_overlay(GTK_OVERLAY(pane), empty);
        g_signal_connect(selection, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                             auto* self = static_cast<RemoteFiles*>(data);
                             if (!self->closed)
                                 self->update_actions();
                         }),
                         this);
        g_signal_connect(view, "activate", G_CALLBACK(+[](GtkColumnView*, guint pos, gpointer data) {
                             static_cast<RemoteFiles*>(data)->activate(pos);
                         }),
                         this);
        auto* click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect(click, "pressed",
                         G_CALLBACK(+[](GtkGestureClick*, int, double x, double y, gpointer data) {
                             static_cast<RemoteFiles*>(data)->context_menu(x, y);
                         }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(view), GTK_EVENT_CONTROLLER(click));
        on_action(hidden, "toggled", [this] {
            gtk_filter_changed(GTK_FILTER(filter), GTK_FILTER_CHANGE_DIFFERENT);
            report("");
            update_count();
            update_actions();
        });
        auto* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
        g_signal_connect(
            drop, "drop",
            G_CALLBACK(+[](GtkDropTarget*, const GValue* value, double, double, gpointer data) -> gboolean {
                auto* self = static_cast<RemoteFiles*>(data);
                auto* list = gdk_file_list_get_files(static_cast<GdkFileList*>(g_value_get_boxed(value)));
                if (!list || list->next)
                    self->report("请一次拖入一个文件", true);
                else if (gtk_widget_is_sensitive(self->upload))
                    self->transfer(Transfer::upload, G_FILE(list->data));
                else
                    return false;
                return true;
            }),
            this);
        gtk_widget_add_controller(pane, GTK_EVENT_CONTROLLER(drop));
    }

    void build(GtkWindow* parent, int id) {
        auto* header = column(6, "file-header");
        window = file_window(parent, header);
        const auto connection = "SSH " + std::to_string(id) + " · " + host;
        gtk_window_set_title(window, ("远程文件管理 · " + connection).c_str());
        gtk_window_set_default_size(window, 800, 550);
        body = column(10, "remote-files");
        gtk_window_set_child(window, body);
        auto* line = add(header, row(8));
        auto* title = add(line, limit(label(connection, "shell-name")));
        gtk_label_set_max_width_chars(GTK_LABEL(title), 20);
        gtk_widget_set_size_request(title, 92, -1);
        gtk_widget_set_tooltip_text(title, connection.c_str());
        gtk_widget_set_cursor_from_name(title, "grab");
        nav = add(line, grow(row(5)));
        add(line, close_button(window));
        up = add(nav, button(nullptr, "go-up-symbolic", "上级目录",
                             [this] { navigate(fs::path(directory).parent_path()); }));
        add(nav, button(nullptr, "go-home-symbolic", "远程主目录", [this] { navigate("~"); }));
        path = add(nav, grow(gtk_entry_new()));
        gtk_entry_set_placeholder_text(GTK_ENTRY(path), "输入远程目录后按回车");
        on_action(path, "activate", [this] { navigate(gtk_editable_get_text(GTK_EDITABLE(path))); });
        auto* focus = gtk_event_controller_focus_new();
        g_signal_connect(focus, "leave", G_CALLBACK(+[](GtkEventControllerFocus*, gpointer data) {
                             auto& self = *static_cast<RemoteFiles*>(data);
                             if (!self.closed && !self.directory.empty())
                                 gtk_editable_set_text(GTK_EDITABLE(self.path), self.directory.c_str());
                         }),
                         this);
        gtk_widget_add_controller(path, focus);
        add(nav, button(nullptr, "view-refresh-symbolic", "刷新目录",
                        [this] { navigate(directory.empty() ? terminal_dir : directory); }));
        add(nav, button("终端目录", "utilities-terminal-symbolic", "转到此 SSH 终端的当前目录",
                        [this] { navigate(terminal_dir); }));
        bar = add(header, row(4));
        upload = add(bar, button(
                              "上传", "go-top-symbolic", "也可向列表拖入一个本机文件",
                              [this] { transfer(Transfer::upload); }, "primary"));
        download = add(bar, button("下载", "go-bottom-symbolic", "保存到本机",
                                   [this] { transfer(Transfer::download); }));
        create =
            add(bar, button("新建目录", "folder-new-symbolic", nullptr, [this] { ask(FileRequest::mkdir); }));
        preview = add(bar, button("预览", "image-x-generic-symbolic", "预览图片",
                                  [this] { transfer(Transfer::preview); }));
        rename = add(bar, button("重命名", nullptr, nullptr, [this] { ask(FileRequest::rename); }));
        copy = add(bar, button(nullptr, "edit-copy-symbolic", "复制远程路径", [this] {
                       if (const auto* file = selected()) {
                           gdk_clipboard_set_text(gtk_widget_get_clipboard(body), full_path(*file).c_str());
                           report("已复制远程路径");
                       }
                   }));
        insert = add(bar, button(nullptr, "utilities-terminal-symbolic", "将路径填入原终端，不执行", [this] {
                         const auto* file = selected();
                         if (file && fill && fill(path_argument(full_path(*file))))
                             report("路径已发送到终端，请检查后按回车");
                         else
                             report("请切回此 SSH 终端并回到提示符", true);
                     }));
        remove = add(bar, button(
                              nullptr, "user-trash-symbolic", "删除文件、链接或空目录",
                              [this] { ask(FileRequest::remove); }, "remove"));
        auto* space = add(bar, grow(row()));
        gtk_widget_set_size_request(space, 44, -1);
        gtk_widget_set_cursor_from_name(space, "grab");
        hidden = add(bar, gtk_check_button_new_with_label("显示隐藏文件"));
        build_list();
        prompt = add(body, column(8, "file-prompt"));
        gtk_widget_set_visible(prompt, false);
        auto* footer = add(body, row(10));
        count = add(footer, label("", "muted"));
        spinner = add(footer, gtk_spinner_new());
        status = add(footer, grow(limit(label("", "muted"))));
        follow = add(footer, gtk_check_button_new_with_label("跟随终端目录"));
        on_action(follow, "toggled", [this] {
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(follow)))
                navigate(terminal_dir);
        });
        auto* keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType,
                                        gpointer data) -> gboolean {
                             auto& self = *static_cast<RemoteFiles*>(data);
                             if (key == GDK_KEY_Escape && gtk_widget_get_visible(self.prompt)) {
                                 self.dismiss();
                                 return true;
                             }
                             if (key == GDK_KEY_F5 && !self.busy()) {
                                 self.navigate(self.directory.empty() ? self.terminal_dir : self.directory);
                                 return true;
                             }
                             return false;
                         }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
        g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
                             auto& self = *static_cast<RemoteFiles*>(data);
                             if (self.transferring) {
                                 self.report("请在传输结束后关闭窗口");
                                 return true;
                             }
                             self.closed = true;
                             return false;
                         }),
                         this);
        update_actions();
    }

public:
    ~RemoteFiles() {
        if (pending) {
            g_cancellable_cancel(pending);
            g_object_unref(pending);
        }
    }

    static std::weak_ptr<RemoteFiles> open(GtkWindow* parent, int id, const string& dest,
                                           const string& socket, const string& cwd,
                                           std::function<bool(const string&)> fill_path = {}) {
        auto self = std::make_shared<RemoteFiles>();
        self->host = dest;
        self->control = socket;
        self->fill = std::move(fill_path);
        self->terminal_dir = cwd.starts_with('/') ? cwd : "~";
        self->build(parent, id);
        // Only the window owns its controller. All asynchronous replies and the
        // terminal's shortcut refer weakly to this particular connection.
        g_object_set_data_full(
            G_OBJECT(self->window), "remote-files", new std::shared_ptr<RemoteFiles>(self),
            [](gpointer data) { delete static_cast<std::shared_ptr<RemoteFiles>*>(data); });
        self->present();
        self->navigate(self->terminal_dir);
        return self;
    }

    void present() { gtk_window_present(window); }

    void sync_directory(const string& cwd) {
        if (!cwd.starts_with('/') || cwd == terminal_dir || busy())
            return;
        terminal_dir = cwd;
        if (gtk_check_button_get_active(GTK_CHECK_BUTTON(follow)))
            navigate(terminal_dir);
    }

    void close() {
        if (!closed) {
            closed = true;
            gtk_window_destroy(window);
        }
    }
};
} // namespace vtepilot::ui
