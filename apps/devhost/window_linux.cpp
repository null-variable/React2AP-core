// Does the same as window_mac.mm.
#include <glib-unix.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "app_memory.h"
#include "audio.h"
#include "engine/json.h"
#include "folder_watch.h"
#include "host.h"
#include "piano.h"
#include "platform/files.h"
#include "window.h"

// Last, because of its macros.
#include <gdk/gdkx.h>

using namespace react2ap;
namespace fs = std::filesystem;

namespace {

// In units of GTK.
constexpr int smallestWidth = 560, barMargin = 6, barSpacing = 8;
constexpr guint frameMilliseconds = 16, pollMilliseconds = 100;

// Key codes of X, which stand for places on the keyboard.
constexpr Piano::Codes pianoKeys{38, 25, 39, 26, 40, 41, 28, 42, 29, 43, 30, 44, 45, 32, 46, 33, 47, 52, 53};

class DevWindow {
public:
    explicit DevWindow(const WindowOptions& options)
        : folder(options.resources),
          isApp(options.isApp),
          host(std::make_unique<DevHost>([this](ScreenSize size) {
              fitTo(size);
              return true;
          }, options.isApp ? "standalone" : "devhost")),
          audio(std::make_unique<AudioDevice>(*host)),
          piano(pianoKeys, [this](const MidiBytes& message) { audio->play(message); }) {
        if (!isApp) watch.emplace(folder);
        makeWindow();
        load();
        if (isApp) recall();
        openAudio();
        gtk_window_present(GTK_WINDOW(window));
        frameTimer = g_timeout_add(frameMilliseconds, [](gpointer me) -> gboolean {
            static_cast<DevWindow*>(me)->host->update();
            return G_SOURCE_CONTINUE;
        }, this);
        pollTimer = g_timeout_add(pollMilliseconds, [](gpointer me) -> gboolean {
            static_cast<DevWindow*>(me)->poll();
            return G_SOURCE_CONTINUE;
        }, this);
    }

    ~DevWindow() {
        remember();
        g_source_remove(frameTimer);
        g_source_remove(pollTimer);
        gdk_event_handler_set([](GdkEvent* event, gpointer) { gtk_main_do_event(event); }, nullptr, nullptr);
        gdk_window_remove_filter(nullptr, filter, this);
        closeDialog();
        audio.reset();
        host.reset();  // Closes the plugin's screen while its parent is still there.
        g_signal_handlers_disconnect_by_data(tempo, this);
        g_signal_handlers_disconnect_by_data(holder, this);
        XDestroyWindow(display(), area);
        gtk_widget_destroy(window);
    }

    DevWindow(const DevWindow&) = delete;
    DevWindow& operator=(const DevWindow&) = delete;

private:
    // ---- Plugin

    void poll() {
        if (audio->hasChanged()) openAudio();
        if (watch && watch->hasChanged()) load();
    }

    void load() {
        const auto errors = host->load(folder);
        if (errors.empty()) {
            // The window of the plugin before went with it.
            gui = nullptr;
            loadProblem.clear();
            piano.releaseAll();
            gtk_window_set_title(GTK_WINDOW(window), host->info().name.c_str());
            gtk_widget_set_sensitive(keyboard, host->takesMidi());
            openScreen();
            if (!isApp) std::cout << R"({"loaded":)" << jsonString(host->info().id) << "}" << std::endl;
        } else {
            loadProblem = errors.front().message;
            if (!isApp) std::cout << errorsToJson(errors) << std::endl;
        }
        showStatus();
    }

    // Before the audio starts.
    void recall() {
        if (!host->plugin()) return;
        const AppMemory memory(appDataFolder(host->info()));
        if (const auto state = memory.state(); state && !host->setState(*state))
            loadProblem = "The settings of the last time cannot be read";
        const auto settings = memory.settings();
        host->setSignal(settings.signal);
        lastSignal = settings.signal;
        showSignal();
        showTempo(settings.tempo);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(keyboard), settings.keyboard);
    }

    void remember() const {
        if (!isApp || !host->plugin()) return;
        const AppSettings settings{lastSignal, changeTempo(), isChecked(keyboard)};
        AppMemory(appDataFolder(host->info())).save(settings, host->state());
    }

    void openScreen() {
        const auto* plugin = host->plugin();
        const auto* found = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
        ScreenSize size;
        isResizable = false;
        if (found && found->create(plugin, CLAP_WINDOW_API_X11, false)) {
            gui = found;
            // Keeps the size the user has chosen, unless the plugin asks for another one now.
            ScreenSize wanted;
            gui->set_scale(plugin, 1);
            gui->get_size(plugin, &wanted.width, &wanted.height);
            const bool isSame = wanted == declared;
            declared = wanted;
            gui->set_scale(plugin, scale());
            gui->get_size(plugin, &size.width, &size.height);
            isResizable = gui->can_resize(plugin);
            if (isResizable && isSame) {
                size = shown;
                gui->adjust_size(plugin, &size.width, &size.height);
                gui->set_size(plugin, size.width, size.height);
            }
            clap_window_t parent{};
            parent.api = CLAP_WINDOW_API_X11;
            parent.x11 = area;
            gui->set_parent(plugin, &parent);
            gui->show(plugin);
        } else {
            declared = {};
        }
        fitTo(size);
    }

    // ---- Window

    Display* display() const { return GDK_DISPLAY_XDISPLAY(gtk_widget_get_display(window)); }
    int factor() const { return gtk_widget_get_scale_factor(window); }
    // GTK enlarges everything by whole numbers, and text also by the resolution.
    double scale() const {
        const double resolution = gdk_screen_get_resolution(gtk_widget_get_screen(window));
        return factor() * (resolution > 0 ? resolution / 96 : 1);
    }
    int length(uint32_t pixels) const { return static_cast<int>(std::ceil(static_cast<double>(pixels) / factor())); }

    void fitTo(ScreenSize size) {
        shown = size;
        int barHeight = 0;
        gtk_widget_get_preferred_height(bar, nullptr, &barHeight);
        const int width = std::max(length(size.width), smallestWidth), height = std::max(length(size.height), 1);
        fitted = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
        gtk_widget_set_size_request(holder, isResizable ? -1 : width, isResizable ? -1 : height);
        gtk_window_set_resizable(GTK_WINDOW(window), isResizable);
        gtk_window_resize(GTK_WINDOW(window), width, barHeight + height);
        arrange();
    }

    // Puts the plugin's screen in the middle.
    void arrange() const {
        const int width = std::max(static_cast<int>(shown.width), 1), height = std::max(static_cast<int>(shown.height), 1);
        const int space = static_cast<int>(given.width) * factor();
        XMoveResizeWindow(display(), area, std::max(0, (space - width) / 2), 0, static_cast<unsigned>(width),
                          static_cast<unsigned>(height));
    }

    void takeSize(ScreenSize next) {
        // GTK also tells the size when it has not changed.
        const bool isNew = !(next == given);
        given = next;
        if (gui && isResizable && isNew && !(next == fitted)) {
            const auto pixels = static_cast<uint32_t>(factor());
            ScreenSize size{std::max(next.width * pixels, 1u), std::max(next.height * pixels, 1u)};
            gui->adjust_size(host->plugin(), &size.width, &size.height);
            gui->set_size(host->plugin(), size.width, size.height);
            shown = size;
        }
        arrange();
    }

    // The window has come to a display with another scale.
    void rescale() {
        ScreenSize size;
        if (gui) {
            gui->set_scale(host->plugin(), scale());
            gui->get_size(host->plugin(), &size.width, &size.height);
        }
        fitTo(size);
    }

    void makeWindow() {
        window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window), "React2AP");
        gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);

        signal = gtk_combo_box_text_new();
        // In the order of Signal.
        for (const char* name : {"Silence", "Sine 440 Hz", "Noise", "Audio file\u2026", "Audio input"})
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(signal), name);
        gtk_combo_box_set_active(GTK_COMBO_BOX(signal), 0);
        play = gtk_toggle_button_new_with_label("Play");
        tempo = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(tempo), 5);
        gtk_entry_set_text(GTK_ENTRY(tempo), "120");
        keyboard = gtk_check_button_new_with_label("Keyboard");
        gtk_widget_set_sensitive(keyboard, FALSE);
        gtk_widget_set_tooltip_text(keyboard, "Play notes with the keys A to ; and change the octave with Z and X");
        status = gtk_label_new("");
        gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(status), 1);  // Takes what is left, and does not widen the window.
        gtk_label_set_xalign(GTK_LABEL(status), 0);
        auto* colors = pango_attr_list_new();
        pango_attr_list_insert(colors, pango_attr_foreground_new(196 * 257, 43 * 257, 28 * 257));
        gtk_label_set_attributes(GTK_LABEL(status), colors);
        pango_attr_list_unref(colors);

        bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, barSpacing);
        gtk_container_set_border_width(GTK_CONTAINER(bar), barMargin);
        gtk_widget_set_size_request(bar, smallestWidth, -1);
        for (GtkWidget* control : {signal, play, tempo, gtk_label_new("BPM"), keyboard})
            gtk_box_pack_start(GTK_BOX(bar), control, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(bar), status, TRUE, TRUE, 0);

        holder = gtk_drawing_area_new();
        auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_pack_start(GTK_BOX(content), bar, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(content), holder, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(window), content);
        gtk_widget_show_all(content);

        // A window of X for the plugin, which GTK does not know.
        gtk_widget_realize(holder);
        area = XCreateSimpleWindow(display(), GDK_WINDOW_XID(gtk_widget_get_window(holder)), 0, 0, 1, 1, 0, 0, 0);
        XSelectInput(display(), area, KeyPressMask | KeyReleaseMask | FocusChangeMask);
        XMapWindow(display(), area);
        XSync(display(), False);

        connect(window, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean {
                    gtk_main_quit();  // The destructor closes everything in order.
                    return TRUE;
                }));
        connect(window, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer me) -> gboolean {
                    static_cast<DevWindow*>(me)->piano.releaseAll();
                    return FALSE;
                }));
        connect(window, "notify::scale-factor",
                G_CALLBACK(+[](GObject*, GParamSpec*, gpointer me) { static_cast<DevWindow*>(me)->rescale(); }));
        connect(holder, "size-allocate", G_CALLBACK(+[](GtkWidget*, GdkRectangle* space, gpointer me) {
                    static_cast<DevWindow*>(me)->takeSize({static_cast<uint32_t>(space->width), static_cast<uint32_t>(space->height)});
                }));
        connect(signal, "changed", G_CALLBACK(+[](GtkWidget*, gpointer me) { static_cast<DevWindow*>(me)->chooseSignal(); }));
        connect(play, "toggled", G_CALLBACK(+[](GtkWidget*, gpointer me) { static_cast<DevWindow*>(me)->togglePlay(); }));
        connect(tempo, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer me) -> gboolean {
                    static_cast<DevWindow*>(me)->changeTempo();
                    return FALSE;
                }));
        connect(keyboard, "toggled", G_CALLBACK(+[](GtkWidget*, gpointer me) {
                    static_cast<DevWindow*>(me)->piano.releaseAll();
                    static_cast<DevWindow*>(me)->leaveControls();
                }));
        gdk_window_add_filter(nullptr, filter, this);
        gdk_event_handler_set([](GdkEvent* event, gpointer me) {
            if (!static_cast<DevWindow*>(me)->takes(*event)) gtk_main_do_event(event);
        }, this, nullptr);
    }

    void connect(GtkWidget* widget, const char* name, GCallback callback) { g_signal_connect(widget, name, callback, this); }

    void showStatus() const { showProblem(loadProblem.empty() ? audioProblem : loadProblem); }
    void showProblem(const std::string& problem) const {
        gtk_label_set_text(GTK_LABEL(status), problem.c_str());
        gtk_widget_set_tooltip_text(status, problem.empty() ? nullptr : problem.c_str());
    }

    // ---- Keys

    void leaveControls() const { gtk_window_set_focus(GTK_WINDOW(window), nullptr); }

    bool pressKey(int code, unsigned state) {
        if (!gtk_widget_get_sensitive(keyboard) || !isChecked(keyboard) || (state & ControlMask)) return false;
        return piano.press(code);
    }

    // Sees each event before the control it is for. True when that must not get it.
    bool takes(GdkEvent& event) {
        auto* target = gtk_get_event_widget(&event);
        if (!target || gtk_widget_get_toplevel(target) != window) return false;
        if (event.type == GDK_BUTTON_PRESS) takeKeyboard(event.button.time);
        if (event.type == GDK_KEY_RELEASE) return piano.release(event.key.hardware_keycode);
        if (event.type != GDK_KEY_PRESS) return false;
        if (gtk_window_get_focus(GTK_WINDOW(window)) == tempo) {
            if (event.key.keyval != GDK_KEY_Return && event.key.keyval != GDK_KEY_KP_Enter) return false;
            leaveControls();  // Ends the editing.
            return true;
        }
        return pressKey(event.key.hardware_keycode, event.key.state);
    }

    // The window manager does not do this when the plugin's screen has the keyboard, which is inside the window.
    void takeKeyboard(guint32 time) const {
        ::Window focused = 0;
        int revert = 0;
        XGetInputFocus(display(), &focused, &revert);
        const auto own = GDK_WINDOW_XID(gtk_widget_get_window(window));
        if (focused == own) return;
        gdk_x11_display_error_trap_push(gtk_widget_get_display(window));
        XSetInputFocus(display(), own, RevertToParent, time);
        gdk_x11_display_error_trap_pop_ignored(gtk_widget_get_display(window));
    }

    // The keys that the plugin's screen gives back.
    static GdkFilterReturn filter(GdkXEvent* native, GdkEvent*, gpointer data) {
        auto& me = *static_cast<DevWindow*>(data);
        const auto& event = *static_cast<const XEvent*>(native);
        if (event.type != KeyPress && event.type != KeyRelease && event.type != FocusOut) return GDK_FILTER_CONTINUE;
        if (event.xany.window != me.area) return GDK_FILTER_CONTINUE;
        if (event.type == KeyPress) me.pressKey(static_cast<int>(event.xkey.keycode), event.xkey.state);
        else if (event.type == KeyRelease) me.piano.release(static_cast<int>(event.xkey.keycode));
        else me.piano.releaseAll();
        return GDK_FILTER_REMOVE;
    }

    // ---- Controls

    static bool isChecked(GtkWidget* button) { return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button)) != FALSE; }

    void openAudio() {
        audioProblem = audio->open(lastSignal == Signal::device);
        showStatus();
    }

    void showSignal() const { gtk_combo_box_set_active(GTK_COMBO_BOX(signal), static_cast<int>(lastSignal)); }

    void chooseSignal() {
        const auto chosen = static_cast<Signal>(gtk_combo_box_get_active(GTK_COMBO_BOX(signal)));
        if (chosen == lastSignal) return;  // Set by showSignal().
        if (chosen == Signal::file) {
            showSignal();  // Stays with the one before until there is a file.
            openDialog();
            return;
        }
        host->setSignal(chosen);
        useSignal(chosen);
    }

    void useSignal(Signal next) {
        const bool hadInput = lastSignal == Signal::device;
        lastSignal = next;
        showSignal();
        if (hadInput != (next == Signal::device)) openAudio();
        showStatus();
    }

    void openDialog() {
        closeDialog();
        dialog = gtk_file_chooser_dialog_new("Open", GTK_WINDOW(window), GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL,
                                             "_Open", GTK_RESPONSE_ACCEPT, nullptr);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
        auto* filter = gtk_file_filter_new();
        gtk_file_filter_set_name(filter, "Audio");
        for (const char* pattern : {"*.[wW][aA][vV]", "*.[aA][iI][fF]", "*.[aA][iI][fF][fF]", "*.[fF][lL][aA][cC]"})
            gtk_file_filter_add_pattern(filter, pattern);
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
        connect(dialog, "response", G_CALLBACK(+[](GtkDialog*, gint response, gpointer me) {
                    static_cast<DevWindow*>(me)->answer(response == GTK_RESPONSE_ACCEPT);
                }));
        gtk_window_present(GTK_WINDOW(dialog));
    }

    void answer(bool isChosen) {
        std::optional<fs::path> file;
        if (char* path = isChosen ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog)) : nullptr) {
            file = path;
            g_free(path);
        }
        closeDialog();
        std::string problem;
        if (!file) return;
        if (host->setFile(*file, problem)) useSignal(Signal::file);
        else showProblem(problem);
    }

    void closeDialog() {
        if (dialog) gtk_widget_destroy(std::exchange(dialog, nullptr));
    }

    void togglePlay() const {
        const bool on = isChecked(play);
        gtk_button_set_label(GTK_BUTTON(play), on ? "Stop" : "Play");
        host->setPlaying(on);
    }

    // Takes what is in the field, which may still be being edited.
    double changeTempo() const {
        const double wanted = std::strtod(gtk_entry_get_text(GTK_ENTRY(tempo)), nullptr);
        const double value = wanted > 0 ? std::clamp(wanted, 20.0, 999.0) : 120;
        showTempo(value);
        return value;
    }

    void showTempo(double value) const {
        char text[32]{};
        std::snprintf(text, sizeof text, "%g", value);
        gtk_entry_set_text(GTK_ENTRY(tempo), text);
        host->setTempo(value);
    }

    const fs::path folder;
    const bool isApp;
    std::optional<FolderWatch> watch;
    std::unique_ptr<DevHost> host;
    std::unique_ptr<AudioDevice> audio;
    Piano piano;
    const clap_plugin_gui_t* gui = nullptr;  // Null while no screen is shown.
    ScreenSize declared, shown;  // `declared` is without the scale, `shown` in pixels.
    ScreenSize fitted, given;    // Of `holder` in units of GTK: what fitTo() asked for, and what it has.
    bool isResizable = false;
    std::string audioProblem, loadProblem;
    Signal lastSignal = Signal::silence;

    guint frameTimer = 0, pollTimer = 0;
    GtkWidget* window = nullptr;
    GtkWidget* bar = nullptr;
    GtkWidget* holder = nullptr;  // Below the bar.
    ::Window area = 0;            // Holds the plugin's screen, inside `holder`.
    GtkWidget* signal = nullptr;
    GtkWidget* play = nullptr;
    GtkWidget* tempo = nullptr;
    GtkWidget* keyboard = nullptr;
    GtkWidget* status = nullptr;
    GtkWidget* dialog = nullptr;  // While it is open.
};

}  // namespace

int react2ap::runWindow(const WindowOptions& options) {
    // Plugins give a window of X11, also in a Wayland session.
    setenv("GDK_BACKEND", "x11", 1);
    gtk_disable_setlocale();  // Numbers keep their point.
    if (!gtk_init_check(nullptr, nullptr)) {
        std::cerr << "Cannot open a window. There is no X server or XWayland.\n";
        return 1;
    }
    DevWindow window(options);
    for (const int ending : {SIGINT, SIGTERM, SIGHUP})
        g_unix_signal_add(ending, [](gpointer) -> gboolean {
            gtk_main_quit();
            return G_SOURCE_CONTINUE;
        }, nullptr);
    gtk_main();
    return 0;
}
