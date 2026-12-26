#pragma once
#include "sftp.hpp"

namespace vtepilot::ui {
inline bool previewable(const RemoteEntry& item) {
    return item.regular() && item.size <= preview_limit && image_path(item.name) && remote_name(item.name) &&
           scp_path("/" + item.name);
}

// Coordinates are logical pixels relative to the center of the viewport.
// Keep one texture at its original resolution, including at high zoom levels.
struct PictureView {
    int width = 1, height = 1;
    int viewport_width = 1, viewport_height = 1;
    double scale = 0, x = 0, y = 0;

    double fit() const {
        return std::min({1., double(viewport_width) / width, double(viewport_height) / height});
    }

    double zoom() const { return scale ? scale : fit(); }

    void pan(double dx, double dy) {
        const double horizontal = std::max(0., (width * zoom() - viewport_width) / 2);
        const double vertical = std::max(0., (height * zoom() - viewport_height) / 2);
        x = std::clamp(dx, -horizontal, horizontal);
        y = std::clamp(dy, -vertical, vertical);
    }

    void resize(int w, int h) {
        viewport_width = std::max(w, 1);
        viewport_height = std::max(h, 1);
        pan(x, y);
    }

    // Preserve the pixel under the pointer or between the two fingers, even
    // when the center of the pinch moves while its span changes.
    void magnify(double value, double from_x, double from_y, double to_x, double to_y) {
        if (!std::isfinite(value) || value <= 0)
            return;
        const double previous = zoom();
        scale = std::clamp(value, std::min(.05, fit()), 16.);
        const double ratio = scale / previous;
        pan(to_x + (x - from_x) * ratio, to_y + (y - from_y) * ratio);
    }

    void reset() { scale = x = y = 0; }
};

class PicturePreview : public std::enable_shared_from_this<PicturePreview> {
    GtkWindow* window;
    Widget canvas, picture, title, info, count, previous, next, zoom_tools, percent, message;
    PictureView view;
    double start_x = 0, start_y = 0, pinch_scale = 0;
    std::optional<graphene_point_t> pointer;
    fs::path directory;
    string host, control;
    vector<string> names;
    size_t index = 0;
    bool loading = false;
    GCancellable* listing = nullptr;

    void update() {
        gtk_widget_set_sensitive(previous, !loading && index > 0);
        gtk_widget_set_sensitive(next, !loading && index + 1 < names.size());
        set(count, std::to_string(index + 1) + " / " + std::to_string(names.size()));
    }

    void report(const string& text) {
        set(message, text);
        gtk_widget_set_visible(message, !text.empty());
    }

    void allocate(int w, int h) {
        view.resize(w, h);
        const double zoom = view.zoom();
        const graphene_point_t origin{float((w - view.width * zoom) / 2 + view.x),
                                      float((h - view.height * zoom) / 2 + view.y)};
        auto* transform = gsk_transform_scale(gsk_transform_translate(nullptr, &origin), zoom, zoom);
        gtk_widget_allocate(picture, view.width, view.height, -1, transform);
        if (gtk_picture_get_paintable(GTK_PICTURE(picture)))
            set(percent, std::to_string(std::max(1L, std::lround(zoom * 100))) + "%");
    }

    void zoom(double value, double x = 0, double y = 0) {
        view.magnify(value, x, y, x, y);
        gtk_widget_queue_allocate(canvas);
    }

    void fit() {
        view.reset();
        gtk_widget_queue_allocate(canvas);
    }

    void gestures() {
        // After a pinch claims the first contact, GtkGestureSingle must not
        // start a new pan or a double tap with the second finger.
        auto* drag = gtk_gesture_drag_new();
        gtk_gesture_single_set_exclusive(GTK_GESTURE_SINGLE(drag), true);
        g_signal_connect(drag, "drag-begin", G_CALLBACK(+[](GtkGestureDrag*, double, double, gpointer data) {
                             auto& self = *static_cast<PicturePreview*>(data);
                             self.start_x = self.view.x;
                             self.start_y = self.view.y;
                         }),
                         this);
        g_signal_connect(drag, "drag-update",
                         G_CALLBACK(+[](GtkGestureDrag*, double dx, double dy, gpointer data) {
                             auto& self = *static_cast<PicturePreview*>(data);
                             self.view.pan(self.start_x + dx, self.start_y + dy);
                             gtk_widget_queue_allocate(self.canvas);
                         }),
                         this);
        g_signal_connect(
            drag, "drag-end", G_CALLBACK(+[](GtkGestureDrag* gesture, double dx, double dy, gpointer data) {
                auto& self = *static_cast<PicturePreview*>(data);
                auto* event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(gesture));
                if (event && gdk_event_get_event_type(event) == GDK_TOUCH_END &&
                    self.view.zoom() <= self.view.fit() && std::abs(dx) > 60 &&
                    std::abs(dx) > 2 * std::abs(dy))
                    self.step(dx < 0 ? 1 : -1);
            }),
            this);
        gtk_widget_add_controller(canvas, GTK_EVENT_CONTROLLER(drag));

        auto* pinch = gtk_gesture_zoom_new();
        g_signal_connect(pinch, "begin",
                         G_CALLBACK(+[](GtkGesture* gesture, GdkEventSequence*, gpointer data) {
                             auto& self = *static_cast<PicturePreview*>(data);
                             gtk_gesture_set_state(gesture, GTK_EVENT_SEQUENCE_CLAIMED);
                             self.pinch_scale = self.view.zoom();
                             gtk_gesture_get_bounding_box_center(gesture, &self.start_x, &self.start_y);
                             self.start_x -= self.view.viewport_width / 2.;
                             self.start_y -= self.view.viewport_height / 2.;
                         }),
                         this);
        g_signal_connect(pinch, "scale-changed",
                         G_CALLBACK(+[](GtkGestureZoom* gesture, double factor, gpointer data) {
                             auto& self = *static_cast<PicturePreview*>(data);
                             double x;
                             double y;
                             if (!gtk_gesture_get_bounding_box_center(GTK_GESTURE(gesture), &x, &y))
                                 return;
                             x -= self.view.viewport_width / 2.;
                             y -= self.view.viewport_height / 2.;
                             self.view.magnify(self.pinch_scale * factor, self.start_x, self.start_y, x, y);
                             self.start_x = x;
                             self.start_y = y;
                             gtk_widget_queue_allocate(self.canvas);
                         }),
                         this);
        gtk_widget_add_controller(canvas, GTK_EVENT_CONTROLLER(pinch));

        auto* click = gtk_gesture_click_new();
        gtk_gesture_single_set_exclusive(GTK_GESTURE_SINGLE(click), true);
        g_signal_connect(click, "pressed",
                         G_CALLBACK(+[](GtkGestureClick*, int n, double x, double y, gpointer data) {
                             if (n != 2)
                                 return;
                             auto& self = *static_cast<PicturePreview*>(data);
                             if (self.view.scale)
                                 return self.fit();
                             self.zoom(std::max(1., self.view.zoom() * 2), x - self.view.viewport_width / 2.,
                                       y - self.view.viewport_height / 2.);
                         }),
                         this);
        gtk_widget_add_controller(canvas, GTK_EVENT_CONTROLLER(click));

        // Wayland scroll events may not carry a position. Motion is already
        // relative to the canvas, without the titlebar and surface borders.
        auto* motion = gtk_event_controller_motion_new();
        auto track = +[](GtkEventControllerMotion*, double x, double y, gpointer data) {
            static_cast<PicturePreview*>(data)->pointer = graphene_point_t{float(x), float(y)};
        };
        g_signal_connect(motion, "enter", G_CALLBACK(track), this);
        g_signal_connect(motion, "motion", G_CALLBACK(track), this);
        gtk_widget_add_controller(canvas, motion);
        auto* wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
        g_signal_connect(
            wheel, "scroll",
            G_CALLBACK(+[](GtkEventControllerScroll* ctrl, double, double dy, gpointer data) -> gboolean {
                auto& self = *static_cast<PicturePreview*>(data);
                if (gtk_event_controller_scroll_get_unit(ctrl) == GDK_SCROLL_UNIT_SURFACE)
                    dy /= 40;
                const double value = self.view.zoom() * std::pow(1.25, -dy);
                if (self.pointer)
                    self.zoom(value, self.pointer->x - self.view.viewport_width / 2.,
                              self.pointer->y - self.view.viewport_height / 2.);
                else
                    self.zoom(value);
                return true;
            }),
            this);
        gtk_widget_add_controller(canvas, wheel);
    }

    bool key(guint value) {
        switch (value) {
        case GDK_KEY_Escape:
            gtk_window_close(window);
            break;
        case GDK_KEY_Left:
        case GDK_KEY_Page_Up:
            step(-1);
            break;
        case GDK_KEY_Right:
        case GDK_KEY_Page_Down:
            step(1);
            break;
        case GDK_KEY_plus:
        case GDK_KEY_equal:
        case GDK_KEY_KP_Add:
            zoom(view.zoom() * 1.25);
            break;
        case GDK_KEY_minus:
        case GDK_KEY_KP_Subtract:
            zoom(view.zoom() / 1.25);
            break;
        case GDK_KEY_0:
            fit();
            break;
        case GDK_KEY_1:
            zoom(1);
            break;
        default:
            return false;
        }
        return true;
    }

    void build(GtkWindow* parent) {
        auto* header = row(12, "picture-header");
        window = file_window(parent, header);
        auto* description = add(header, grow(column(1)));
        gtk_widget_set_cursor_from_name(description, "grab");
        title = add(description, limit(label("", "picture-name")));
        info = add(description, limit(label("", "muted")));
        count = add(header, label("", "muted"));
        add(header, close_button(window));

        auto* body = column(0);
        gtk_window_set_child(window, body);
        auto* overlay = add(body, gtk_overlay_new());
        gtk_widget_set_vexpand(overlay, true);
        canvas = column(0, "picture-canvas");
        gtk_overlay_set_child(GTK_OVERLAY(overlay), canvas);
        gtk_widget_set_overflow(canvas, GTK_OVERFLOW_HIDDEN);
        picture = add(canvas, gtk_picture_new());
        gtk_widget_set_can_target(picture, false);
        g_object_set_data(G_OBJECT(canvas), "picture-view", this);
        gtk_widget_set_layout_manager(
            canvas, gtk_custom_layout_new(
                        [](Widget) { return GTK_SIZE_REQUEST_CONSTANT_SIZE; },
                        [](Widget, GtkOrientation, int, int* min, int* natural, int* mb, int* nb) {
                            *min = *natural = 96;
                            *mb = *nb = -1;
                        },
                        [](Widget w, int width, int height, int) {
                            static_cast<PicturePreview*>(g_object_get_data(G_OBJECT(w), "picture-view"))
                                ->allocate(width, height);
                        }));
        message = limit(label("", "notice"));
        gtk_widget_set_halign(message, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(message, GTK_ALIGN_CENTER);
        gtk_widget_set_can_target(message, false);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), message);

        auto* bar = add(body, row(6, "picture-tools"));
        gtk_widget_set_halign(bar, GTK_ALIGN_CENTER);
        auto tool = [](Widget group, const char* symbol, const char* tip, Action run) {
            auto* item = add(group, button(nullptr, symbol, tip, std::move(run)));
            gtk_accessible_update_property(GTK_ACCESSIBLE(item), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
            gtk_widget_set_size_request(item, 44, 44);
            return item;
        };
        previous = tool(bar, "go-previous-symbolic", "上一张", [this] { step(-1); });
        next = tool(bar, "go-next-symbolic", "下一张", [this] { step(1); });
        add(bar, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
        zoom_tools = add(bar, row(6));
        tool(zoom_tools, "zoom-out-symbolic", "缩小", [this] { zoom(view.zoom() / 1.25); });
        auto* original = add(zoom_tools, button("100%", nullptr, "原始大小", [this] { zoom(1); }));
        gtk_widget_set_size_request(original, 72, 44);
        percent = gtk_button_get_child(GTK_BUTTON(original));
        tool(zoom_tools, "zoom-in-symbolic", "放大", [this] { zoom(view.zoom() * 1.25); });
        tool(zoom_tools, "zoom-fit-best-symbolic", "适应窗口", [this] { fit(); });

        gestures();
        auto* keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey*, guint value, guint, GdkModifierType mods,
                                        gpointer data) -> gboolean {
                             return !(mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) &&
                                    static_cast<PicturePreview*>(data)->key(value);
                         }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
    }

    void begin_image(const string& path) {
        const string source = host.empty() ? path : host + " · " + path;
        gtk_window_set_title(window, source.c_str());
        gtk_widget_set_tooltip_text(title, source.c_str());
        set(title, names[index]);
        set(info, host);
        gtk_picture_set_paintable(GTK_PICTURE(picture), nullptr);
        gtk_picture_set_alternative_text(GTK_PICTURE(picture), names[index].c_str());
        gtk_widget_set_sensitive(zoom_tools, false);
        set(percent, "—");
        view.reset();
    }

    bool display(const string& file, const Notice& notify) {
        struct stat details{};
        if (stat(file.c_str(), &details) || !S_ISREG(details.st_mode) || details.st_size > preview_limit) {
            notify("请选择可读取的图片文件，最大 32 MiB");
            return false;
        }
        g_autoptr(GdkTexture) texture = gdk_texture_new_from_filename(file.c_str(), nullptr);
        if (!texture) {
            notify("无法预览这张图片");
            return false;
        }
        gtk_picture_set_paintable(GTK_PICTURE(picture), GDK_PAINTABLE(texture));
        gtk_widget_set_sensitive(zoom_tools, true);
        view.width = gdk_texture_get_width(texture);
        view.height = gdk_texture_get_height(texture);
        g_autofree char* size = g_format_size(details.st_size);
        set(info, (host.empty() ? "" : host + " · ") + std::to_string(view.width) + " × " +
                      std::to_string(view.height) + " · " + size);
        report("");
        fit();
        return true;
    }

    void step(int delta) {
        if (loading || (delta < 0 ? index == 0 : index + 1 >= names.size()))
            return;
        if (!host.empty() && Transfer::active)
            return report("已有文件正在传输，请稍后再试");
        index = delta < 0 ? index - 1 : index + 1;
        const string path = directory / names[index];
        begin_image(path);
        loading = !host.empty();
        update();
        auto weak = weak_from_this();
        auto notice = [weak](const string& text) {
            if (auto self = weak.lock())
                self->report(text);
        };
        if (host.empty()) {
            display(path, notice);
            return;
        }
        // The preview owns its connection and directory snapshot. Never use
        // a new terminal, the browser's new selection, or a local temp name.
        auto job = std::make_unique<Transfer>(Transfer::preview, canvas, host, control, path, notice);
        job->preview_ready = [weak](GtkWindow*, const Transfer& item) {
            if (auto self = weak.lock())
                self->display(item.temporary, item.notify);
        };
        job->finished = [weak](bool) {
            if (auto self = weak.lock()) {
                self->loading = false;
                self->update();
            }
        };
        Transfer::choose(std::move(job));
    }

    void populate(vector<string> files) {
        auto it = std::find(files.begin(), files.end(), names[index]);
        if (it == files.end())
            return;
        index = it - files.begin();
        names = std::move(files);
        update();
    }

    void list_remote() {
        string path = directory;
        if (path == "~" || path.starts_with("~/"))
            path.replace(0, 1, ".");
        listing = g_cancellable_new();
        request_files(host, control, {FileRequest::list, path}, listing,
                      [weak = weak_from_this()](RemoteDirectory result, const string& error) {
                          auto self = weak.lock();
                          if (!self || !error.empty())
                              return;
                          const bool hidden = self->names.front().starts_with('.');
                          vector<string> files;
                          for (auto& item : result.entries)
                              if ((hidden || !item.name.starts_with('.')) && previewable(item))
                                  files.push_back(std::move(item.name));
                          self->populate(std::move(files));
                      });
    }

    void list_local() {
        struct Scan {
            std::weak_ptr<PicturePreview> preview;
            fs::path path;
            bool hidden;
            vector<string> files;
        };

        listing = g_cancellable_new();
        g_autoptr(GTask) task = g_task_new(
            nullptr, listing,
            [](GObject*, GAsyncResult* result, gpointer) {
                auto& scan = *static_cast<Scan*>(g_task_get_task_data(G_TASK(result)));
                if (auto self = scan.preview.lock())
                    self->populate(std::move(scan.files));
            },
            nullptr);
        g_task_set_task_data(
            task,
            new Scan{weak_from_this(), directory.empty() ? "." : directory, names[0].starts_with('.'), {}},
            [](gpointer data) { delete static_cast<Scan*>(data); });
        g_task_run_in_thread(task, [](GTask* current, gpointer, gpointer data, GCancellable* cancel) {
            auto& scan = *static_cast<Scan*>(data);
            std::error_code error;
            for (fs::directory_iterator it(scan.path, error), end; it != end && !error; it.increment(error)) {
                if (g_cancellable_is_cancelled(cancel))
                    break;
                const string name = it->path().filename();
                struct stat details{};
                if ((scan.hidden || !name.starts_with('.')) && image_path(name) &&
                    visible(name, false) == name && !lstat(it->path().c_str(), &details) &&
                    S_ISREG(details.st_mode) && details.st_size <= preview_limit)
                    scan.files.push_back(name);
            }
            std::sort(scan.files.begin(), scan.files.end());
            g_task_return_boolean(current, true);
        });
    }

    static void open(GtkWindow* parent, const string& file, const fs::path& path, const Notice& notify,
                     const string& host, const string& control, vector<string> files) {
        auto self = std::make_shared<PicturePreview>();
        self->directory = path.parent_path();
        self->names = {path.filename()};
        self->host = host;
        self->control = control;
        self->build(parent);
        self->begin_image(path);
        if (!self->display(file, notify))
            return gtk_window_destroy(self->window);
        g_object_set_data_full(
            G_OBJECT(self->window), "picture-preview", new std::shared_ptr<PicturePreview>(self),
            [](gpointer data) { delete static_cast<std::shared_ptr<PicturePreview>*>(data); });
        gtk_window_set_default_size(self->window, std::clamp(self->view.width, 420, 880),
                                    std::clamp(self->view.height + 120, 300, 740));
        self->update();
        gtk_window_present(self->window);
        if (!files.empty())
            self->populate(std::move(files));
        else if (host.empty())
            self->list_local();
        else
            self->list_remote();
    }

public:
    ~PicturePreview() {
        if (listing) {
            g_cancellable_cancel(listing);
            g_object_unref(listing);
        }
    }

    static void local(GtkWindow* parent, const string& file, const Notice& notify) {
        open(parent, file, file, notify, {}, {}, {});
    }

    static void remote(Transfer::Job job, vector<string> files = {}) {
        job->preview_ready = [files = std::move(files)](GtkWindow* parent, const Transfer& item) mutable {
            open(parent, item.temporary, item.remote, item.notify, item.host, item.control, std::move(files));
        };
        Transfer::choose(std::move(job));
    }
};
} // namespace vtepilot::ui
