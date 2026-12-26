#pragma once
#include <gtk/gtk.h>
#include <functional>
#include <optional>
#include <utility>

namespace vtepilot::ui {
// GTK can report the scheme directly on newer desktops. In particular on X11
// it may only know the theme name, even when the settings portal is available.
class SystemTheme {
    static constexpr auto appearance = "org.freedesktop.appearance";
    static constexpr guint32 prefer_dark = 1, prefer_light = 2;

    GtkSettings* gtk = gtk_settings_get_default();
    GSettings* desktop = nullptr;
    GDBusProxy* portal = nullptr;
    guint32 portal_scheme = 0;
    std::optional<bool> applied;
    std::function<void(bool)> apply;

#if GTK_CHECK_VERSION(4, 20, 0)
    static constexpr auto setting = "gtk-interface-color-scheme";

    GtkInterfaceColorScheme scheme() const {
        GtkInterfaceColorScheme value;
        g_object_get(gtk, setting, &value, nullptr);
        return value;
    }
#else
    static constexpr auto setting = "gtk-application-prefer-dark-theme";
#endif

    bool prefers_dark() const {
#if GTK_CHECK_VERSION(4, 20, 0)
        const auto value = scheme();
        if (value == GTK_INTERFACE_COLOR_SCHEME_LIGHT || value == GTK_INTERFACE_COLOR_SCHEME_DARK)
            return value == GTK_INTERFACE_COLOR_SCHEME_DARK;
#endif
        gboolean dark = false;
        g_autofree char* name = nullptr;
        g_object_get(gtk, "gtk-theme-name", &name, "gtk-application-prefer-dark-theme", &dark, nullptr);
        const char* override_name = g_getenv("GTK_THEME");
        g_autofree char* theme = g_ascii_strdown(override_name ? override_name : name, -1);
        return dark || g_str_has_suffix(theme, "dark") || g_str_equal(theme, "highcontrastinverse");
    }

    void refresh() {
        const bool dark = prefers_dark();
        if (applied != dark) {
            applied = dark;
            apply(dark);
        }
    }

    // On backends without native scheme reporting, provide GTK's in-process
    // setting too, so its own dialogs and menus follow the same preference.
    void sync_fallback() {
        auto value = portal_scheme;
        if (value != prefer_dark && value != prefer_light && desktop) {
            g_autofree char* pref = g_settings_get_string(desktop, "color-scheme");
            if (g_str_equal(pref, "prefer-dark"))
                value = prefer_dark;
            else if (g_str_equal(pref, "prefer-light"))
                value = prefer_light;
        }
        if (value != prefer_dark && value != prefer_light) {
            gtk_settings_reset_property(gtk, setting);
        } else {
#if GTK_CHECK_VERSION(4, 20, 0)
            g_object_set(gtk, setting,
                         value == prefer_dark ? GTK_INTERFACE_COLOR_SCHEME_DARK
                                              : GTK_INTERFACE_COLOR_SCHEME_LIGHT,
                         nullptr);
#else
            g_object_set(gtk, setting, value == prefer_dark, nullptr);
#endif
        }
        refresh();
    }

    void watch_desktop() {
        auto* source = g_settings_schema_source_get_default();
        if (!source)
            return;
        g_autoptr(GSettingsSchema) schema =
            g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", true);
        if (!schema || !g_settings_schema_has_key(schema, "color-scheme"))
            return;
        desktop = g_settings_new_full(schema, nullptr, nullptr);
        g_signal_connect(desktop, "changed::color-scheme",
                         G_CALLBACK(+[](GSettings*, const char*, gpointer data) {
                             static_cast<SystemTheme*>(data)->sync_fallback();
                         }),
                         this);
    }

    void read_portal() {
        // ReadAll also works with version 1 of the portal. Don't wait for a
        // response at startup, and ignore it if the window has already closed.
        const char* groups[] = {appearance, nullptr};
        g_dbus_proxy_call(
            portal, "ReadAll", g_variant_new("(^as)", groups), G_DBUS_CALL_FLAGS_NONE, -1, nullptr,
            [](GObject* obj, GAsyncResult* result, gpointer) {
                g_autoptr(GVariant) reply = g_dbus_proxy_call_finish(G_DBUS_PROXY(obj), result, nullptr);
                auto* self = static_cast<SystemTheme*>(g_object_get_data(obj, "vtepilot-theme"));
                if (!self || !reply || !g_variant_is_of_type(reply, G_VARIANT_TYPE("(a{sa{sv}})")))
                    return;
                g_autoptr(GVariant) settings = g_variant_get_child_value(reply, 0);
                g_autoptr(GVariant) group = g_variant_lookup_value(settings, appearance, nullptr);
                g_autoptr(GVariant) value =
                    group ? g_variant_lookup_value(group, "color-scheme", nullptr) : nullptr;
                self->update_portal(value);
            },
            nullptr);
    }

    void update_portal(GVariant* value) {
        portal_scheme =
            value && g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32) ? g_variant_get_uint32(value) : 0;
        sync_fallback();
    }

    void watch_portal() {
        auto flags = GDBusProxyFlags(G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                                     G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START_AT_CONSTRUCTION);
        portal = g_dbus_proxy_new_for_bus_sync(
            G_BUS_TYPE_SESSION, flags, nullptr, "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", nullptr, nullptr);
        if (!portal)
            return;
        g_object_set_data(G_OBJECT(portal), "vtepilot-theme", this);
        g_signal_connect(
            portal, "g-signal",
            G_CALLBACK(+[](GDBusProxy*, const char*, const char* signal, GVariant* params, gpointer data) {
                if (!g_str_equal(signal, "SettingChanged") ||
                    !g_variant_is_of_type(params, G_VARIANT_TYPE("(ssv)")))
                    return;
                const char* group;
                const char* key;
                g_autoptr(GVariant) value = nullptr;
                g_variant_get(params, "(&s&sv)", &group, &key, &value);
                if (g_str_equal(group, appearance) && g_str_equal(key, "color-scheme"))
                    static_cast<SystemTheme*>(data)->update_portal(value);
            }),
            this);
        g_signal_connect(portal, "notify::g-name-owner",
                         G_CALLBACK(+[](GDBusProxy* proxy, GParamSpec*, gpointer data) {
                             auto* self = static_cast<SystemTheme*>(data);
                             g_autofree char* owner = g_dbus_proxy_get_name_owner(proxy);
                             if (owner)
                                 self->read_portal();
                             else
                                 self->update_portal(nullptr);
                         }),
                         this);
        read_portal();
    }

public:
    SystemTheme(const SystemTheme&) = delete;
    SystemTheme& operator=(const SystemTheme&) = delete;

    explicit SystemTheme(std::function<void(bool)> on_change) : apply(std::move(on_change)) {
        for (const auto* name : {"notify::gtk-interface-color-scheme", "notify::gtk-theme-name",
                                 "notify::gtk-application-prefer-dark-theme"})
            g_signal_connect(gtk, name, G_CALLBACK(+[](GtkSettings*, GParamSpec*, gpointer data) {
                                 static_cast<SystemTheme*>(data)->refresh();
                             }),
                             this);
#if GTK_CHECK_VERSION(4, 20, 0)
        if (scheme() != GTK_INTERFACE_COLOR_SCHEME_UNSUPPORTED) {
            refresh();
            return;
        }
#endif
        watch_desktop();
        watch_portal();
        sync_fallback();
    }

    ~SystemTheme() {
        g_signal_handlers_disconnect_by_data(gtk, this);
        if (desktop) {
            g_signal_handlers_disconnect_by_data(desktop, this);
            g_object_unref(desktop);
        }
        if (portal) {
            g_signal_handlers_disconnect_by_data(portal, this);
            g_object_set_data(G_OBJECT(portal), "vtepilot-theme", nullptr);
            g_object_unref(portal);
        }
    }
};
} // namespace vtepilot::ui
