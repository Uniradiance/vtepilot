#pragma once
#include "ssh.hpp"
#include "widgets.hpp"

namespace vtepilot::ui {
inline void ssh_picker(Widget footer, const fs::path& config, Action back,
                       std::function<void(const string&)> connect) {
    clear(footer);
    auto* line = add(footer, row(4));
    add(line, button(nullptr, "go-previous-symbolic", "返回", std::move(back)));
    auto* entry = add(line, grow(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "SSH 别名或 user@host");
    on_action(entry, "changed", [entry] { gtk_widget_remove_css_class(entry, "error"); });
    add(footer, label("远程使用 Bash · 沿用当前回传设置", "muted"));
    auto* list = column(2);
    auto* scroller = add(footer, scroll(list, 0, 160));
    auto* warning = add(footer, label("", "warning"));
    gtk_label_set_wrap(GTK_LABEL(warning), true);
    gtk_label_set_wrap_mode(GTK_LABEL(warning), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(warning), 30);
    gtk_widget_set_visible(warning, false);
    auto report = [warning](const string& message) {
        set(warning, message);
        gtk_widget_set_visible(warning, !message.empty());
    };

    auto choice = [list, scroller, connect, report](const string& host, bool saved) {
        auto* item = add(list, row(3));
        auto* b = add(
            item, grow(button(nullptr, nullptr, host.c_str(), [connect, host] { connect(host); }, "option")));
        gtk_button_set_child(GTK_BUTTON(b), limit(label(host)));
        if (saved) {
            auto remove = [list, scroller, item, host, report] {
                try {
                    SshAddresses{}.set_saved(host, false);
                    gtk_box_remove(GTK_BOX(list), item);
                    gtk_widget_set_visible(scroller, gtk_widget_get_first_child(list) != nullptr);
                    report("");
                } catch (const std::exception& e) {
                    report(string("无法移除地址 · ") + e.what());
                }
            };
            add(item, button(nullptr, "user-trash-symbolic", ("移除保存的地址 " + host).c_str(), remove,
                             "close-terminal"));
        }
    };
    auto aliases = ssh_hosts(config);
    for (const auto& host : aliases)
        choice(host, false);
    auto configured = [aliases = std::move(aliases)](const string& host) {
        return std::find(aliases.begin(), aliases.end(), host) != aliases.end();
    };
    try {
        for (const auto& host : SshAddresses{}.load())
            if (!configured(host))
                choice(host, true);
    } catch (const std::exception& e) {
        report(string("无法加载已保存的地址 · ") + e.what());
    }
    gtk_widget_set_visible(scroller, gtk_widget_get_first_child(list) != nullptr);

    auto activate = [entry, connect, configured, report] {
        auto host = trim(gtk_editable_get_text(GTK_EDITABLE(entry)));
        if (!ssh_target(host)) {
            style(entry, "error");
            gtk_widget_grab_focus(entry);
            return;
        }
        try {
            if (!configured(host))
                SshAddresses{}.set_saved(host, true);
        } catch (const std::exception& e) {
            return report(string("无法保存地址 · ") + e.what());
        }
        connect(host);
    };
    on_action(entry, "activate", activate);
    add(line, button("连接", nullptr, "新地址自动保存在 vtepilot 中，不修改 SSH 配置", activate, "option"));
    gtk_widget_grab_focus(entry);
}
} // namespace vtepilot::ui
