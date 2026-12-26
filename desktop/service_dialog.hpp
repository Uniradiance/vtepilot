#pragma once
#include "backend.hpp"
#include "services.hpp"
#include "widgets.hpp"

namespace vtepilot::ui {
class ServiceDialog {
    Services book;
    std::function<void(Services&)> apply;
    GtkWindow* dialog;
    Widget profiles, remove, form, save, name, endpoint, auth, key, key_note, model, models, discover;
    Widget context, limit, runtime, harness, box, image, message, warning, advanced;
    const vector<string> methods{"none", "key", "env", "dsh"};
    vector<string> runtimes{"docker", "podman", "bwrap", "distrobox"};
    size_t index = 0;
    Service original, new_service;
    std::unique_ptr<Backend> probe;
    guint timer = 0;
    bool loading = false, confirming = false;

    static string get(Widget field) { return trim(gtk_editable_get_text(GTK_EDITABLE(field))); }

    static void put(Widget field, const string& value) {
        gtk_editable_set_text(GTK_EDITABLE(field), value.c_str());
    }

    static Widget input(const char* hint) {
        auto* w = grow(gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(w), hint);
        return w;
    }

    static Widget field(Widget parent, const char* text, Widget input) {
        auto* line = add(parent, row(12));
        auto* caption = add(line, label(text, "option-name"));
        gtk_widget_set_size_request(caption, 94, -1);
        gtk_label_set_mnemonic_widget(GTK_LABEL(caption), input);
        return add(line, grow(input));
    }

    static Widget dropdown(const vector<string>& names, Action change) {
        auto* list = gtk_string_list_new(nullptr);
        for (const auto& name : names)
            gtk_string_list_append(list, name.c_str());
        auto* w = gtk_drop_down_new(G_LIST_MODEL(list), nullptr);
        g_signal_connect_data(
            w, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                auto call = *static_cast<Action*>(data);
                call();
            }),
            new Action(std::move(change)),
            [](gpointer data, GClosure*) { delete static_cast<Action*>(data); }, G_CONNECT_DEFAULT);
        return w;
    }

    static size_t selection(Widget w) { return gtk_drop_down_get_selected(GTK_DROP_DOWN(w)); }

    static void select(Widget w, const vector<string>& ids, const string& id) {
        const auto found = std::find(ids.begin(), ids.end(), id);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(w), found == ids.end() ? 0 : found - ids.begin());
    }

    void update_fields() {
        if (loading)
            return;
        const string& source = methods.at(selection(auth));
        const string& launcher = runtimes.at(selection(runtime));
        gtk_expander_set_label(GTK_EXPANDER(advanced),
                               ("dsh 运行环境 · " + (launcher.empty() ? "自定义" : launcher)).c_str());
        const bool has_key = source == "key";
        gtk_widget_set_visible(gtk_widget_get_parent(key), has_key);
        set(key_note, has_key           ? "密钥保存在本机仅本人可读的文件中，未加密。"
                      : source == "env" ? "使用启动程序时的 VTEPILOT_MODEL_KEY。"
                      : source == "dsh"
                          ? (launcher == "distrobox" ? "使用容器中 dsh 的 DeepSeek API Key，仅发往官方接口。"
                                                     : "使用本机 dsh 的 DeepSeek API Key，仅发往官方接口。")
                          : "只在服务允许匿名访问时使用。");
        gtk_widget_set_visible(gtk_widget_get_parent(harness),
                               launcher == "distrobox" || launcher == "bwrap");
        gtk_widget_set_visible(gtk_widget_get_parent(box), launcher == "distrobox");
        gtk_widget_set_visible(gtk_widget_get_parent(image), launcher == "docker" || launcher == "podman");
        gtk_widget_set_sensitive(discover, !launcher.empty());
        const auto url = get(endpoint);
        const bool plain = url.starts_with("http://") && !url.starts_with("http://127.0.0.1:") &&
                           !url.starts_with("http://localhost:") && !url.starts_with("http://[::1]:");
        set(warning, plain ? "HTTP 会明文传输消息和密钥。远程服务建议使用 HTTPS。"
                           : "各服务的上下文独立，切换时保留窗口内的聊天和草稿。远程 API 可能计费。");
    }

    void reset_status() {
        gtk_widget_remove_css_class(message, "success");
        style(message, "warning");
        set(message, "");
    }

    void reset_list() {
        reset_status();
        gtk_widget_set_visible(models, false);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(models), nullptr);
    }

    void load(size_t i, Service value) {
        loading = true;
        index = i;
        original = std::move(value);
        put(name, original.name);
        put(endpoint, original.endpoint);
        put(model, original.model);
        put(key, "");
        g_object_set(key, "placeholder-text",
                     i < book.items.size() && !book.items[i].key.empty() ? "已保存，留空沿用原密钥"
                                                                         : "输入 API Key",
                     nullptr);
        put(harness, original.harness);
        put(box, original.box);
        put(image, original.image);
        select(auth, methods, original.auth);
        select(runtime, runtimes, original.runtime);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(context), original.context);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(limit), original.max_tokens);
        reset_list();
        confirming = false;
        gtk_button_set_label(GTK_BUTTON(remove), "移除");
        gtk_widget_set_sensitive(remove, i && i < book.items.size());
        set(message, "");
        loading = false;
        update_fields();
    }

    void list(size_t i, const string& preset = {}) {
        loading = true;
        auto* names = gtk_string_list_new(nullptr);
        for (const auto& entry : book.items)
            gtk_string_list_append(names, entry.name.c_str());
        if (i == book.items.size())
            gtk_string_list_append(names, "新服务");
        gtk_drop_down_set_model(GTK_DROP_DOWN(profiles), G_LIST_MODEL(names));
        g_object_unref(names);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(profiles), i);
        if (i == book.items.size())
            new_service = book.create(preset);
        load(i, i == book.items.size() ? new_service : book.draft(i));
    }

    Service read() {
        Service entry = original;
        entry.name = get(name);
        entry.endpoint = get(endpoint);
        entry.model = get(model);
        entry.auth = methods.at(selection(auth));
        entry.key = get(key);
        entry.runtime = runtimes.at(selection(runtime));
        entry.harness = get(harness);
        entry.box = get(box);
        entry.image = get(image);
        for (auto* input : {context, limit})
            gtk_spin_button_update(GTK_SPIN_BUTTON(input));
        entry.context = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(context));
        entry.max_tokens = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(limit));
        if (!index && entry != original && entry.name == original.name)
            entry.name = entry.model;
        return entry;
    }

    void display_models() {
        auto* menu = gtk_popover_new();
        auto* items = column(3, "choices");
        auto* list = scroll(items, 0, 275);
        gtk_widget_set_size_request(list, 295, -1);
        gtk_popover_set_child(GTK_POPOVER(menu), list);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(models), menu);
        for (const auto& info : probe->models) {
            auto* option =
                add(items, button(
                               nullptr, nullptr, info.id.c_str(),
                               [this, menu, info] {
                                   gtk_popover_popdown(GTK_POPOVER(menu));
                                   put(model, info.id);
                                   gtk_spin_button_set_value(GTK_SPIN_BUTTON(context), info.context);
                               },
                               "option"));
            gtk_button_set_child(GTK_BUTTON(option), ui::limit(label(info.id)));
        }
        gtk_widget_remove_css_class(message, "warning");
        style(message, "success");
        set(message, "已读取 " + std::to_string(probe->models.size()) + " 个模型，请选择默认模型。");
        gtk_widget_set_visible(models, true);
        gtk_menu_button_popup(GTK_MENU_BUTTON(models));
    }

    bool poll() {
        probe->pump();
        if (probe->status() == Status::connecting)
            return true;
        gtk_widget_set_sensitive(form, true);
        gtk_widget_set_sensitive(save, true);
        if (probe->status() == Status::ready)
            display_models();
        else
            set(message, probe->failure());
        probe.reset();
        timer = 0;
        return false;
    }

    void refresh() {
        try {
            reset_list();
            probe = make_backend(book.probe(read()));
            set(message, "正在读取模型列表…");
            gtk_widget_set_sensitive(form, false);
            gtk_widget_set_sensitive(save, false);
            timer = g_timeout_add(
                50, +[](gpointer data) -> gboolean { return static_cast<ServiceDialog*>(data)->poll(); },
                this);
        } catch (const std::exception& e) {
            set(message, e.what());
        }
    }

    void commit() {
        reset_status();
        try {
            auto updated = book;
            updated.select(index, read());
            apply(updated);
            gtk_window_destroy(dialog);
        } catch (const std::exception& e) {
            set(message, e.what());
        }
    }

    void toolbar() {
        auto* bar = add(form, row());
        profiles = add(bar, grow(dropdown({}, [this] {
                           auto i = selection(profiles);
                           if (!loading && i <= book.items.size())
                               load(i, i == book.items.size() ? new_service : book.draft(i));
                       })));
        auto* create = add(bar, gtk_menu_button_new());
        gtk_menu_button_set_label(GTK_MENU_BUTTON(create), "添加服务");
        auto* menu = gtk_popover_new();
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(create), menu);
        auto* items = column(3, "choices");
        gtk_popover_set_child(GTK_POPOVER(menu), items);
        for (const char* preset : {"Unsloth", "FLM", "DeepSeek", "自定义"}) {
            const char* title = string_view(preset) == "DeepSeek" ? "DeepSeek · dsh" : preset;
            add(items, button(title, nullptr, nullptr, [this, preset, menu] {
                    gtk_popover_popdown(GTK_POPOVER(menu));
                    list(book.items.size(), preset);
                    gtk_widget_grab_focus(endpoint);
                }));
        }
        remove = add(bar, button(
                              "移除", nullptr, "保存后移除此服务和已保存的密钥",
                              [this] {
                                  if (!confirming) {
                                      confirming = true;
                                      gtk_button_set_label(GTK_BUTTON(remove), "确认移除");
                                      return;
                                  }
                                  book.items.erase(book.items.begin() + index);
                                  if (book.active == index)
                                      book.active = 0;
                                  else if (book.active > index)
                                      --book.active;
                                  list(book.active);
                                  set(message, "保存后移除服务和已保存的密钥，原会话文件保留。");
                              },
                              "remove"));
    }

    void fields() {
        toolbar();
        add(form, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        name = field(form, "服务名称", input("例如，家里的 Unsloth"));
        endpoint = field(form, "API 地址", input("http://127.0.0.1:端口/v1"));
        auto* connection = add(form, label("使用 OpenAI 兼容的 Chat Completions 流式接口。", "muted"));
        gtk_widget_set_margin_start(connection, 106);
        auth = field(form, "身份验证",
                     dropdown({"无需密钥", "填写 API Key", "VTEPILOT_MODEL_KEY", "复用 dsh 的 API Key"},
                              [this] { update_fields(); }));
        key = field(form, "API Key", gtk_password_entry_new());
        key_note = add(form, prose("", "muted"));
        gtk_widget_set_margin_start(key_note, 106);
        auto* line = field(form, "默认模型", row(6));
        model = add(line, input("填写模型 ID 或从列表中选择"));
        models = add(line, gtk_menu_button_new());
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(models), "pan-down-symbolic");
        discover = add(
            line, button("读取模型", nullptr, "只请求模型列表，不发送对话", [this] { refresh(); }, "insert"));
        auto* tokens = field(form, "上下文", row());
        context = add(tokens, grow(gtk_spin_button_new_with_range(1024, G_MAXINT, 1024)));
        add(tokens, label("输出上限", "option-name"));
        limit = add(tokens, grow(gtk_spin_button_new_with_range(0, G_MAXINT, 128)));
        auto* hint = add(form, label("单位为 token，输出上限填 0 时由服务决定。", "muted"));
        gtk_widget_set_margin_start(hint, 106);

        vector<string> labels{"Docker", "Podman", "Bubblewrap", "Distrobox"};
        if (book.items.front().runtime.empty()) {
            runtimes.emplace_back();
            labels.push_back("沿用自定义启动命令");
        }
        advanced = add(form, gtk_expander_new("dsh 运行环境"));
        auto* options = column(8);
        gtk_expander_set_child(GTK_EXPANDER(advanced), options);
        gtk_widget_set_margin_top(options, 10);
        runtime = field(options, "启动方式", dropdown(labels, [this] { update_fields(); }));
        harness = field(options, "Harness 目录", input("运行环境中的 deepseek-harness 绝对路径"));
        box = field(options, "容器名称", input("例如 xrt"));
        image = field(options, "本机镜像", input("localhost/vtepilot-dsh:local"));
        on_action(endpoint, "changed", [this] {
            update_fields();
            reset_list();
        });
    }

    ServiceDialog(Widget parent, const Settings& current, std::function<void(Services&)> action)
        : book(current), apply(std::move(action)), dialog(GTK_WINDOW(gtk_window_new())) {
        g_object_bind_property(parent, "css-classes", dialog, "css-classes", G_BINDING_SYNC_CREATE);
        gtk_window_set_transient_for(dialog, GTK_WINDOW(parent));
        gtk_window_set_modal(dialog, true);
        gtk_window_set_destroy_with_parent(dialog, true);
        gtk_window_set_title(dialog, "模型服务");
        gtk_window_set_default_size(dialog, 600, 680);
        auto* root = column(12, "service-dialog");
        gtk_window_set_child(dialog, root);
        auto* heading = add(root, row());
        add(heading, grow(label("模型服务", "appname")));
        add(heading,
            ui::limit(label("使用中 · " + (current.service_name.empty() ? "启动配置" : current.service_name),
                            "muted")));
        form = column(9);
        gtk_widget_set_vexpand(add(root, scroll(form, 140, 0)), true);
        fields();
        warning = add(root, prose("", "muted"));
        message = add(root, prose("", "warning"));
        gtk_label_set_lines(GTK_LABEL(message), 2);
        gtk_label_set_ellipsize(GTK_LABEL(message), PANGO_ELLIPSIZE_END);
        auto* footer = add(root, row());
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        add(footer, button("取消", nullptr, nullptr, [this] { gtk_window_close(dialog); }));
        save = add(footer, button("保存并使用", nullptr, nullptr, [this] { commit(); }, "primary"));
        auto* keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey*, guint k, guint, GdkModifierType,
                                        gpointer data) -> gboolean {
                             if (k != GDK_KEY_Escape)
                                 return false;
                             gtk_window_close(GTK_WINDOW(data));
                             return true;
                         }),
                         dialog);
        gtk_widget_add_controller(GTK_WIDGET(dialog), keys);
        list(book.active);
    }

public:
    ~ServiceDialog() {
        if (timer)
            g_source_remove(timer);
    }

    static void open(Widget parent, const Settings& current, std::function<void(Services&)> apply) {
        auto* self = new ServiceDialog(parent, current, std::move(apply));
        g_object_set_data_full(G_OBJECT(self->dialog), "service-dialog", self,
                               [](gpointer data) { delete static_cast<ServiceDialog*>(data); });
        gtk_window_present(self->dialog);
    }
};
} // namespace vtepilot::ui
