// Shows the screen of a plugin on Linux, inside a window of the host. The plugin starts it with the folder of the
// screen files and the address of the development server, or "", and ends it by closing the socket.
#include <gdk/gdkx.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

// choc's header removes the macro.
constexpr int keyPressType = KeyPress;

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "bridge/screen.h"
#include "choc/gui/choc_WebView.h"
#include "choc/text/choc_JSON.h"
#include "platform/files.h"
#include "platform/screen_link.h"

using namespace react2ap;

namespace {

// The page replaces `receive` with its own function.
constexpr const char* connectScript = R"((() => {
  const post = window.__react2apPost;
  window.__react2ap = { send(text) { post(text); }, receive() {} };
})();)";

constexpr guint retryMilliseconds = 50;
constexpr int mostRetries = 100;

class ScreenProgram {
public:
    ScreenProgram(const std::filesystem::path& folder, const std::optional<std::string>& devServer)
        : link(screenSocket), web(options(folder, devServer)) {
        if (!web.loadedOK()) return;
        web.bind("__react2apPost", [this](const choc::value::ValueView& arguments) {
            if (arguments.isArray() && arguments.size() == 1 && arguments[0].isString())
                send(LinkKind::text, std::string(arguments[0].getString()));
            return choc::value::Value();
        });
        web.addInitScript(connectScript);

        // Not a GtkPlug, which gets the keyboard only from hosts that know XEmbed.
        window = gtk_window_new(GTK_WINDOW_POPUP);
        gtk_container_add(GTK_CONTAINER(window), view());
        g_signal_connect(view(), "button-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventButton* event, gpointer me) -> gboolean {
                             static_cast<ScreenProgram*>(me)->takeKeyboard(event->time);
                             return FALSE;
                         }), this);
        // After the web view, which gives back the keys that the page does not use.
        for (const char* name : {"key-press-event", "key-release-event"})
            g_signal_connect_after(window, name, G_CALLBACK(+[](GtkWidget*, GdkEventKey* event, gpointer me) -> gboolean {
                                       static_cast<ScreenProgram*>(me)->passKey(*event);
                                       return TRUE;
                                   }), this);
        g_unix_fd_add(link.descriptor(), static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR),
                      [](gint, GIOCondition, gpointer me) -> gboolean {
                          static_cast<ScreenProgram*>(me)->receive();
                          return G_SOURCE_CONTINUE;
                      }, this);
        if (devServer) web.navigate(*devServer);
        send(LinkKind::ready);
    }

    bool isLoaded() const { return web.loadedOK(); }

private:
    static choc::ui::WebView::Options options(const std::filesystem::path& folder, const std::optional<std::string>& devServer) {
        using Options = choc::ui::WebView::Options;
        Options o;
        o.customSchemeURI = "react2ap://plugin/";
        if (!devServer)
            o.fetchResource = [folder](const std::string& path) -> std::optional<Options::Resource> {
                auto file = readScreenFile(folder, path);
                if (!file) return {};
                return Options::Resource(file->content, std::move(file->mimeType));
            };
        // Asked only about addresses outside the plugin, as on macOS.
        const auto origin = devServer ? localOrigin(*devServer) : std::nullopt;
        o.shouldAllowRequest = [origin](const Options::Request& request) {
            if (origin && request.type == Options::Request::Type::navigation && localOrigin(request.uri) == origin) return true;
            if (isExternalLink(request.uri)) gtk_show_uri_on_window(nullptr, request.uri.c_str(), GDK_CURRENT_TIME, nullptr);
            return false;
        };
        return o;
    }

    GtkWidget* view() const { return static_cast<GtkWidget*>(web.getViewHandle()); }
    Display* display() const { return GDK_DISPLAY_XDISPLAY(gtk_widget_get_display(window)); }
    Window ownWindow() const { return GDK_WINDOW_XID(gtk_widget_get_window(window)); }

    void send(LinkKind kind, std::string_view content = {}) {
        link.send(kind, content);
        if (link.flush() || isFlushing) return;
        isFlushing = true;
        g_unix_fd_add(link.descriptor(), G_IO_OUT, [](gint, GIOCondition, gpointer me) -> gboolean {
            auto& program = *static_cast<ScreenProgram*>(me);
            program.isFlushing = !program.link.flush();
            return program.isFlushing ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
        }, this);
    }

    void receive() {
        const bool open = link.receive();
        while (const auto message = link.next()) handle(*message);
        // The system removes the window, and nothing here needs saving.
        if (!open) _exit(0);
    }

    void handle(const LinkMessage& message) {
        switch (message.kind) {
            case LinkKind::text:
                web.evaluateJavascript("window.__react2ap.receive(" + choc::json::getEscapedQuotedString(message.content) + ");");
                break;
            case LinkKind::size: resize(message.value<LinkSize>()); break;
            case LinkKind::visible:
                isVisible = message.value<bool>();
                updateVisible();
                break;
            case LinkKind::parent:
                parent = static_cast<Window>(message.value<uint64_t>());
                retries = 0;
                enterParent();
                break;
            case LinkKind::file:
                openDialog(message.value<uint32_t>(), message.content.substr(std::min(sizeof(uint32_t), message.content.size())));
                break;
            case LinkKind::closeFile: closeDialog(); break;
            case LinkKind::ready: break;
        }
    }

    // GTK scales by whole numbers, which keeps canvases sharp. The zoom of the page does the rest.
    void resize(LinkSize size) {
        const int whole = std::max(1, static_cast<int>(size.scale));
        gdk_x11_display_set_window_scale(gtk_widget_get_display(window), whole);
        webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(view()), size.scale / whole);
        const auto length = [&](uint32_t pixels) { return std::max(1, static_cast<int>(std::ceil(pixels / double(whole)))); };
        gtk_widget_set_size_request(window, length(size.width), length(size.height));
        gtk_window_resize(GTK_WINDOW(window), length(size.width), length(size.height));
    }

    // The host may not have sent its window to the X server yet.
    void enterParent() {
        gtk_widget_realize(window);
        gdk_x11_display_error_trap_push(gtk_widget_get_display(window));
        XReparentWindow(display(), ownWindow(), parent, 0, 0);
        isInside = gdk_x11_display_error_trap_pop(gtk_widget_get_display(window)) == 0;
        if (isInside) return updateVisible();
        if (++retries > mostRetries) return;
        g_timeout_add(retryMilliseconds, [](gpointer me) -> gboolean {
            static_cast<ScreenProgram*>(me)->enterParent();
            return G_SOURCE_REMOVE;
        }, this);
    }

    void updateVisible() {
        if (isInside && isVisible) gtk_widget_show(window);
        else gtk_widget_hide(window);
    }

    // No window manager does this for a window inside another one.
    void takeKeyboard(guint32 time) {
        gdk_x11_display_error_trap_push(gtk_widget_get_display(window));
        XSetInputFocus(display(), ownWindow(), RevertToParent, time);
        gdk_x11_display_error_trap_pop_ignored(gtk_widget_get_display(window));
    }

    void passKey(const GdkEventKey& event) {
        if (!parent) return;
        XEvent sent{};
        auto& key = sent.xkey;
        key.type = event.type == GDK_KEY_PRESS ? keyPressType : KeyRelease;
        key.display = display();
        key.window = parent;
        key.root = DefaultRootWindow(display());
        key.time = event.time;
        key.state = event.state & 0xFFFF;  // GTK adds bits of its own above.
        key.keycode = event.hardware_keycode;
        key.same_screen = True;
        gdk_x11_display_error_trap_push(gtk_widget_get_display(window));
        XSendEvent(display(), parent, True, event.type == GDK_KEY_PRESS ? KeyPressMask : KeyReleaseMask, &sent);
        gdk_x11_display_error_trap_pop_ignored(gtk_widget_get_display(window));
    }

    void openDialog(uint32_t number, const std::string& extensions) {
        closeDialog();
        dialogNumber = number;
        dialog = gtk_file_chooser_dialog_new("Open", nullptr, GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL,
                                             "_Open", GTK_RESPONSE_ACCEPT, nullptr);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
        gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(dialog), TRUE);
        auto* filter = gtk_file_filter_new();
        gtk_file_filter_set_name(filter, "Audio");
        std::istringstream list(extensions);
        for (std::string extension; list >> extension;) {
            std::string pattern = "*.";
            for (const unsigned char c : extension)
                pattern += {'[', static_cast<char>(std::tolower(c)), static_cast<char>(std::toupper(c)), ']'};
            gtk_file_filter_add_pattern(filter, pattern.c_str());
        }
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
        g_signal_connect(dialog, "response", G_CALLBACK(+[](GtkDialog*, gint response, gpointer me) {
                             static_cast<ScreenProgram*>(me)->answer(response == GTK_RESPONSE_ACCEPT);
                         }), this);
        gtk_widget_realize(dialog);
        if (const Window owner = hostWindow())
            XSetTransientForHint(display(), GDK_WINDOW_XID(gtk_widget_get_window(dialog)), owner);
        gtk_window_present(GTK_WINDOW(dialog));
    }

    void answer(bool isChosen) {
        std::string content(reinterpret_cast<const char*>(&dialogNumber), sizeof dialogNumber);
        if (char* path = isChosen ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog)) : nullptr) {
            content += path;
            g_free(path);
        }
        closeDialog();
        send(LinkKind::file, content);
    }

    void closeDialog() {
        if (dialog) gtk_widget_destroy(std::exchange(dialog, nullptr));
    }

    // The window around `parent` that the window manager knows, so that the dialog stays in front of it.
    Window hostWindow() const {
        const Atom state = XInternAtom(display(), "WM_STATE", False);
        gdk_x11_display_error_trap_push(gtk_widget_get_display(window));
        Window found = 0;
        for (Window at = parent; at && !found;) {
            Atom type = None;
            int format = 0;
            unsigned long count = 0, rest = 0;
            unsigned char* data = nullptr;
            if (XGetWindowProperty(display(), at, state, 0, 0, False, AnyPropertyType, &type, &format, &count, &rest, &data) != Success) break;
            if (data) XFree(data);
            if (type != None) found = at;
            Window root = 0, above = 0, *children = nullptr;
            unsigned int childCount = 0;
            if (!XQueryTree(display(), at, &root, &above, &children, &childCount)) break;
            if (children) XFree(children);
            at = above == root ? 0 : above;
        }
        gdk_x11_display_error_trap_pop_ignored(gtk_widget_get_display(window));
        return found;
    }

    ScreenLink link;
    choc::ui::WebView web;
    GtkWidget* window = nullptr;
    GtkWidget* dialog = nullptr;  // While it is open.
    uint32_t dialogNumber = 0;
    Window parent = 0;
    int retries = 0;
    bool isInside = false, isVisible = true, isFlushing = false;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    // Hosts give a window of X11, also in a Wayland session.
    setenv("GDK_BACKEND", "x11", 1);
    if (!gtk_init_check(nullptr, nullptr)) return 1;
    const std::string devServer = argv[2];
    ScreenProgram program(fromUtf8(argv[1]), devServer.empty() ? std::nullopt : std::optional(devServer));
    if (!program.isLoaded()) return 1;
    gtk_main();
    return 0;
}
