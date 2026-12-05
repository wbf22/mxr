#include "plugins/clap/ClapEditor.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <poll.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <utility>

#include "plugins/X11Error.h"

namespace mxr {
namespace {

// Owns the X11 display shared by CLAP editor windows and dispatches events for
// the windows we create. Driven from the control thread's frame loop.
class EditorDisplay {
public:
    static EditorDisplay& instance() {
        static EditorDisplay display;
        return display;
    }

    Display* display() {
        if (!display_) {
            display_ = XOpenDisplay(nullptr);
            x11::installErrorHandler(display_);
        }
        return display_;
    }

    void registerWindow(Window window, std::function<void(const XEvent&)> handler) {
        windows_[window] = std::move(handler);
    }

    void unregisterWindow(Window window) { windows_.erase(window); }

    void poll() {
        if (windows_.empty()) return;
        Display* dpy = display();
        if (!dpy) return;

        // Plugin toolkits reset the process-global X error handler, so make ours
        // active again before any plugin code runs and can raise.
        x11::ensureErrorHandler();

        const int xfd = ConnectionNumber(dpy);
        pollfd fd{xfd, POLLIN, 0};
        ::poll(&fd, 1, 0);
        if ((fd.revents & (POLLIN | POLLHUP | POLLERR)) == 0) return;
        drain(dpy);
    }

private:
    EditorDisplay() = default;

    void drain(Display* dpy) {
        while (XPending(dpy) > 0) {
            XEvent event;
            XNextEvent(dpy, &event);
            auto it = windows_.find(event.xany.window);
            if (it != windows_.end()) it->second(event);
        }
    }

    Display* display_ = nullptr;
    std::unordered_map<Window, std::function<void(const XEvent&)>> windows_;
};

} // namespace

class ClapEditor {
public:
    ClapEditor(const clap_plugin_t* plugin, const clap_plugin_gui_t* gui)
        : plugin_(plugin), gui_(gui) {}
    ~ClapEditor();

    bool show();
    void hide();
    bool visible() const { return visible_; }
    void resizeParent(std::uint32_t width, std::uint32_t height);

private:
    bool createWindows(std::uint32_t width, std::uint32_t height);
    void onXEvent(const XEvent& event);
    void onChildWindowCreated(Window child);
    void sendXEmbedMessage(Window target, long message, long detail = 0, long data1 = 0,
                           long data2 = 0);
    void applyHostResize(std::uint32_t width, std::uint32_t height);

    const clap_plugin_t* plugin_ = nullptr;
    const clap_plugin_gui_t* gui_ = nullptr;
    Display* display_ = nullptr;
    Window window_ = 0;
    Window plugParent_ = 0;
    Window plugWindow_ = 0;
    Atom wmDelete_ = None;
    Atom xEmbedAtom_ = None;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool visible_ = false;
    bool activated_ = false;
    bool canResize_ = false;
    bool guiCreated_ = false;
};

ClapEditor::~ClapEditor() {
    if (gui_ && plugin_ && guiCreated_) {
        if (visible_) gui_->hide(plugin_);
        gui_->destroy(plugin_);
    }
    if (display_ && window_) {
        EditorDisplay& display = EditorDisplay::instance();
        display.unregisterWindow(window_);
        if (plugParent_) display.unregisterWindow(plugParent_);
        XDestroyWindow(display_, window_);
        window_ = 0;
        plugParent_ = 0;
        plugWindow_ = 0;
    }
}

bool ClapEditor::show() {
    if (!gui_ || !plugin_) return false;

    if (window_) {
        XMapWindow(display_, plugParent_);
        XMapWindow(display_, window_);
        x11::activateWindow(display_, window_);
        const Window target = plugWindow_ ? plugWindow_ : window_;
        if (x11::windowIsFocusable(display_, target)) {
            XSetInputFocus(display_, target, RevertToParent, CurrentTime);
        }
        XFlush(display_);
        visible_ = true;
        return true;
    }

    const char* api = CLAP_WINDOW_API_X11;
    if (!gui_->is_api_supported(plugin_, api, false)) {
        const char* preferred = nullptr;
        bool floating = false;
        if (gui_->get_preferred_api(plugin_, &preferred, &floating) && preferred) {
            api = preferred;
        }
        if (!gui_->is_api_supported(plugin_, api, false)) return false;
    }

    display_ = EditorDisplay::instance().display();
    if (!display_) return false;

    if (!gui_->create(plugin_, api, false)) return false;
    guiCreated_ = true;
    if (gui_->set_scale) gui_->set_scale(plugin_, 1.0);

    std::uint32_t width = 640;
    std::uint32_t height = 480;
    if (!gui_->get_size(plugin_, &width, &height) || width == 0 || height == 0) {
        width = 640;
        height = 480;
    }
    canResize_ = gui_->can_resize && gui_->can_resize(plugin_);

    if (!createWindows(width, height)) return false;

    clap_window_t parent{};
    parent.api = CLAP_WINDOW_API_X11;
    parent.x11 = static_cast<clap_xwnd>(plugParent_);
    if (!gui_->set_parent(plugin_, &parent) || !gui_->show(plugin_)) {
        EditorDisplay& runLoop = EditorDisplay::instance();
        runLoop.unregisterWindow(window_);
        runLoop.unregisterWindow(plugParent_);
        XDestroyWindow(display_, window_);
        window_ = 0;
        plugParent_ = 0;
        return false;
    }

    XMapWindow(display_, plugParent_);
    XMapWindow(display_, window_);
    XRaiseWindow(display_, window_);
    XSync(display_, False);
    visible_ = true;
    return true;
}

void ClapEditor::hide() {
    if (!window_) return;
    if (gui_ && visible_) gui_->hide(plugin_);
    XUnmapWindow(display_, plugParent_);
    XUnmapWindow(display_, window_);
    XFlush(display_);
    visible_ = false;
}

void ClapEditor::resizeParent(std::uint32_t width, std::uint32_t height) {
    if (!window_ || width == 0 || height == 0) return;
    width_ = width;
    height_ = height;
    XResizeWindow(display_, plugParent_, width, height);
    XResizeWindow(display_, window_, width, height);
    XFlush(display_);
}

void ClapEditor::applyHostResize(std::uint32_t width, std::uint32_t height) {
    if (!window_) return;
    std::uint32_t adjustedWidth = width;
    std::uint32_t adjustedHeight = height;
    if (canResize_ && gui_->adjust_size) {
        gui_->adjust_size(plugin_, &adjustedWidth, &adjustedHeight);
    }
    if (adjustedWidth == 0 || adjustedHeight == 0) return;
    if (gui_->set_size) gui_->set_size(plugin_, adjustedWidth, adjustedHeight);
    resizeParent(adjustedWidth, adjustedHeight);
}

bool ClapEditor::createWindows(std::uint32_t width, std::uint32_t height) {
    const int screen = DefaultScreen(display_);

    window_ = XCreateSimpleWindow(display_, RootWindow(display_, screen), 0, 0, width, height, 0,
                                  BlackPixel(display_, screen), WhitePixel(display_, screen));
    if (!window_) return false;

    XStoreName(display_, window_, "mxr");
    wmDelete_ = XInternAtom(display_, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display_, window_, &wmDelete_, 1);
    xEmbedAtom_ = XInternAtom(display_, "_XEMBED", False);

    XSizeHints* hints = XAllocSizeHints();
    if (hints) {
        hints->flags = PMinSize;
        hints->min_width = hints->min_height = 80;
        if (!canResize_) {
            hints->flags |= PMaxSize;
            hints->max_width = hints->min_width = static_cast<int>(width);
            hints->max_height = hints->min_height = static_cast<int>(height);
        }
        XSetWMNormalHints(display_, window_, hints);
        XFree(hints);
    }

    XSelectInput(display_, window_,
                 StructureNotifyMask | FocusChangeMask | ExposureMask | VisibilityChangeMask);

    XSetWindowAttributes parentAttrs{};
    parentAttrs.override_redirect = True;
    parentAttrs.background_pixel = BlackPixel(display_, screen);
    plugParent_ = XCreateWindow(display_, window_, 0, 0, width, height, 0, CopyFromParent,
                                InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel, &parentAttrs);
    if (!plugParent_) return false;

    XSelectInput(display_, plugParent_, SubstructureNotifyMask | ExposureMask);

    EditorDisplay& runLoop = EditorDisplay::instance();
    runLoop.registerWindow(window_, [this](const XEvent& event) { onXEvent(event); });
    runLoop.registerWindow(plugParent_, [this](const XEvent& event) { onXEvent(event); });

    // The plugin embeds into plugParent_ from its own X11 connection, so the
    // server must have realised our windows before we hand over the id.
    XSync(display_, False);

    width_ = width;
    height_ = height;
    return true;
}

void ClapEditor::onXEvent(const XEvent& event) {
    switch (event.type) {
        case ClientMessage:
            if (event.xclient.window == window_ &&
                static_cast<Atom>(event.xclient.data.l[0]) == wmDelete_) {
                hide();
            }
            break;
        case CreateNotify:
            if (event.xcreatewindow.parent == plugParent_) {
                onChildWindowCreated(event.xcreatewindow.window);
            }
            break;
        case ConfigureNotify: {
            if (event.xconfigure.window != window_) break;
            const int width = event.xconfigure.width;
            const int height = event.xconfigure.height;
            if (width == static_cast<int>(width_) && height == static_cast<int>(height_)) break;
            if (!canResize_) {
                XResizeWindow(display_, window_, width_, height_);
                break;
            }
            applyHostResize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
            break;
        }
        case VisibilityNotify:
            if (event.xvisibility.window == window_ && !activated_) {
                activated_ = true;
                XRaiseWindow(display_, window_);
                if (x11::windowIsFocusable(display_, window_)) {
                    XSetInputFocus(display_, window_, RevertToParent, CurrentTime);
                }
                XSync(display_, False);
            }
            break;
        case DestroyNotify:
            if (event.xdestroywindow.window == plugWindow_) plugWindow_ = 0;
            EditorDisplay::instance().unregisterWindow(event.xdestroywindow.window);
            break;
        default:
            break;
    }
}

void ClapEditor::sendXEmbedMessage(Window target, long message, long detail, long data1,
                                   long data2) {
    if (!display_ || !target || xEmbedAtom_ == None) return;
    if (!x11::windowExists(display_, target)) return;
    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = target;
    event.xclient.message_type = xEmbedAtom_;
    event.xclient.format = 32;
    event.xclient.data.l[0] = CurrentTime;
    event.xclient.data.l[1] = message;
    event.xclient.data.l[2] = detail;
    event.xclient.data.l[3] = data1;
    event.xclient.data.l[4] = data2;
    XSendEvent(display_, target, False, NoEventMask, &event);
}

void ClapEditor::onChildWindowCreated(Window child) {
    // Toolkits (JUCE, etc.) rely on the XEMBED handshake to learn their parent,
    // size their editor and become active.
    plugWindow_ = child;

    long version = 0;
    const Atom infoAtom = XInternAtom(display_, "_XEMBED_INFO", True);
    if (infoAtom != None) {
        Atom actualType = None;
        int actualFormat = 0;
        unsigned long count = 0;
        unsigned long after = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(display_, child, infoAtom, 0, 2, False, infoAtom, &actualType,
                               &actualFormat, &count, &after, &data) == Success &&
            data) {
            if (actualFormat == 32 && count >= 1) {
                version = reinterpret_cast<long*>(data)[0];
            }
            XFree(data);
        }
    }

    sendXEmbedMessage(child, 0 /*XEMBED_EMBEDDED_NOTIFY*/, 0, plugParent_, version);
    XMapWindow(display_, child);
    XResizeWindow(display_, child, width_ > 0 ? width_ : 1, height_ > 0 ? height_ : 1);
    if (x11::windowIsFocusable(display_, child)) {
        XSetInputFocus(display_, child, RevertToParent, CurrentTime);
    }
    sendXEmbedMessage(child, 1 /*XEMBED_WINDOW_ACTIVATE*/, 0, plugParent_, version);
    sendXEmbedMessage(child, 4 /*XEMBED_FOCUS_IN*/, 0, plugParent_, version);
    XSync(display_, False);
}

ClapEditor* createClapEditor(const clap_plugin_t* plugin, const clap_plugin_gui_t* gui) {
    if (!plugin || !gui) return nullptr;
    return new ClapEditor(plugin, gui);
}

void destroyClapEditor(ClapEditor* editor) { delete editor; }

bool showClapEditor(ClapEditor* editor) { return editor && editor->show(); }

void hideClapEditor(ClapEditor* editor) {
    if (editor) editor->hide();
}

bool isClapEditorVisible(const ClapEditor* editor) { return editor && editor->visible(); }

void resizeClapEditorParent(ClapEditor* editor, std::uint32_t width, std::uint32_t height) {
    if (editor) editor->resizeParent(width, height);
}

bool clapEditorAvailable() { return true; }

void pollClapEditorEvents() { EditorDisplay::instance().poll(); }

} // namespace mxr
