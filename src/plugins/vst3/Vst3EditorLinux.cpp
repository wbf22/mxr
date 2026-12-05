#include "plugins/vst3/Vst3Editor.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <poll.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "plugins/X11Error.h"

namespace st = Steinberg;
namespace vst = Steinberg::Vst;
namespace xn = Steinberg::Linux;

namespace mxr {
namespace {

// Owns the X11 display shared by editor windows, and implements the
// Steinberg::Linux::IRunLoop contract plugins use to hand back the file
// descriptors they need serviced (e.g. their own X connection). It is driven
// from the control thread's frame loop, never blocking.
class EditorRunLoop final : public xn::IRunLoop {
public:
    static EditorRunLoop& instance() {
        static EditorRunLoop runLoop;
        return runLoop;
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

    st::tresult PLUGIN_API registerEventHandler(xn::IEventHandler* handler,
                                                xn::FileDescriptor fd) override {
        if (!handler) return st::kInvalidArgument;
        auto& handlers = handlers_[fd];
        if (std::find(handlers.begin(), handlers.end(), handler) == handlers.end()) {
            handlers.push_back(handler);
        }
        return st::kResultTrue;
    }

    st::tresult PLUGIN_API unregisterEventHandler(xn::IEventHandler* handler) override {
        if (!handler) return st::kInvalidArgument;
        for (auto it = handlers_.begin(); it != handlers_.end();) {
            auto& handlers = it->second;
            handlers.erase(std::remove(handlers.begin(), handlers.end(), handler),
                           handlers.end());
            it = handlers.empty() ? handlers_.erase(it) : std::next(it);
        }
        return st::kResultTrue;
    }

    st::tresult PLUGIN_API registerTimer(xn::ITimerHandler* handler,
                                         xn::TimerInterval milliseconds) override {
        if (!handler || milliseconds == 0) return st::kInvalidArgument;
        timers_.push_back({handler, milliseconds, Clock::now() + Millis(milliseconds)});
        return st::kResultTrue;
    }

    st::tresult PLUGIN_API unregisterTimer(xn::ITimerHandler* handler) override {
        if (!handler) return st::kInvalidArgument;
        timers_.erase(std::remove_if(timers_.begin(), timers_.end(),
                                     [handler](const Timer& t) { return t.handler == handler; }),
                      timers_.end());
        return st::kResultTrue;
    }

    void poll() {
        if (windows_.empty() && handlers_.empty() && timers_.empty()) return;

        // Plugin toolkits reset the process-global X error handler, so make ours
        // active again before any plugin code runs and can raise.
        x11::ensureErrorHandler();

        Display* dpy = display();
        const int xfd = dpy ? ConnectionNumber(dpy) : -1;

        std::vector<pollfd> fds;
        fds.reserve(handlers_.size() + 1);
        for (const auto& entry : handlers_) fds.push_back({entry.first, POLLIN, 0});
        if (xfd >= 0) fds.push_back({xfd, POLLIN, 0});

        if (!fds.empty()) ::poll(fds.data(), fds.size(), 0);

        for (const pollfd& p : fds) {
            if ((p.revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
            if (xfd >= 0 && p.fd == xfd) {
                drainX(dpy);
                continue;
            }
            auto it = handlers_.find(p.fd);
            if (it == handlers_.end()) continue;
            // A handler may mutate the map; invoke a snapshot.
            const std::vector<xn::IEventHandler*> handlers = it->second;
            for (xn::IEventHandler* handler : handlers) {
                x11::ensureErrorHandler();
                handler->onFDIsSet(p.fd);
            }
        }

        fireTimers();
    }

    // FUnknown (host-owned singleton: never destroyed, refcount is a no-op).
    st::tresult PLUGIN_API queryInterface(const st::TUID iid, void** obj) override {
        if (st::FUnknownPrivate::iidEqual(iid, xn::IRunLoop::iid) ||
            st::FUnknownPrivate::iidEqual(iid, st::FUnknown::iid)) {
            *obj = static_cast<xn::IRunLoop*>(this);
            return st::kResultTrue;
        }
        *obj = nullptr;
        return st::kNoInterface;
    }
    st::uint32 PLUGIN_API addRef() override { return 1000; }
    st::uint32 PLUGIN_API release() override { return 1000; }

private:
    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::milliseconds;
    struct Timer {
        xn::ITimerHandler* handler;
        xn::TimerInterval interval;
        Clock::time_point next;
    };

    EditorRunLoop() = default;

    void drainX(Display* dpy) {
        while (XPending(dpy) > 0) {
            XEvent event;
            XNextEvent(dpy, &event);
            auto it = windows_.find(event.xany.window);
            if (it != windows_.end()) it->second(event);
        }
    }

    void fireTimers() {
        const Clock::time_point now = Clock::now();
        std::vector<xn::ITimerHandler*> due;
        for (Timer& timer : timers_) {
            if (timer.next <= now) {
                due.push_back(timer.handler);
                timer.next = now + Millis(timer.interval);
            }
        }
        for (xn::ITimerHandler* handler : due) {
            const bool alive =
                std::any_of(timers_.begin(), timers_.end(),
                            [handler](const Timer& t) { return t.handler == handler; });
            if (alive) handler->onTimer();
        }
    }

    Display* display_ = nullptr;
    std::unordered_map<Window, std::function<void(const XEvent&)>> windows_;
    std::unordered_map<xn::FileDescriptor, std::vector<xn::IEventHandler*>> handlers_;
    std::vector<Timer> timers_;
};

} // namespace

class Vst3Editor final : public st::IPlugFrame {
public:
    explicit Vst3Editor(st::IPtr<vst::IEditController> controller)
        : controller_(std::move(controller)) {}
    ~Vst3Editor();

    bool show();
    void hide();

    // IPlugFrame
    st::tresult PLUGIN_API resizeView(st::IPlugView* view, st::ViewRect* newSize) override;

    // FUnknown (host-owned: release() never deletes)
    st::tresult PLUGIN_API queryInterface(const st::TUID iid, void** obj) override;
    st::uint32 PLUGIN_API addRef() override { return 1000; }
    st::uint32 PLUGIN_API release() override { return 1000; }

private:
    bool createWindows(int width, int height, bool resizable);
    void onXEvent(const XEvent& event);
    void onChildWindowCreated(Window child);
    void sendXEmbedMessage(Window target, long message, long detail = 0, long data1 = 0,
                           long data2 = 0);

    st::IPtr<vst::IEditController> controller_;
    st::IPtr<st::IPlugView> view_;
    Display* display_ = nullptr;
    Window window_ = 0;
    Window plugParent_ = 0;
    Window plugWindow_ = 0;
    Atom wmDelete_ = None;
    Atom xEmbedAtom_ = None;
    int width_ = 0;
    int height_ = 0;
    bool visible_ = false;
    bool activated_ = false;
};

Vst3Editor::~Vst3Editor() {
    if (view_) {
        view_->setFrame(nullptr);
        view_->removed();
        view_ = nullptr;
    }
    if (display_ && window_) {
        EditorRunLoop& runLoop = EditorRunLoop::instance();
        runLoop.unregisterWindow(window_);
        if (plugParent_) runLoop.unregisterWindow(plugParent_);
        XDestroyWindow(display_, window_);
        window_ = 0;
        plugParent_ = 0;
        plugWindow_ = 0;
    }
}

bool Vst3Editor::show() {
    activated_ = false;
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
    if (!controller_) return false;

    display_ = EditorRunLoop::instance().display();
    if (!display_) return false;

    st::IPlugView* raw = controller_->createView(vst::ViewType::kEditor);
    if (!raw) return false;
    view_ = st::owned(raw);

    if (view_->isPlatformTypeSupported(st::kPlatformTypeX11EmbedWindowID) != st::kResultTrue) {
        view_ = nullptr;
        return false;
    }

    st::ViewRect rect{};
    if (view_->getSize(&rect) != st::kResultTrue) {
        view_ = nullptr;
        return false;
    }

    const int width = rect.getWidth() > 0 ? rect.getWidth() : 640;
    const int height = rect.getHeight() > 0 ? rect.getHeight() : 480;
    const bool resizable = view_->canResize() == st::kResultTrue;
    if (!createWindows(width, height, resizable)) {
        view_ = nullptr;
        return false;
    }

    view_->setFrame(this);
    if (view_->attached(reinterpret_cast<void*>(static_cast<std::uintptr_t>(plugParent_)),
                        st::kPlatformTypeX11EmbedWindowID) != st::kResultTrue) {
        EditorRunLoop& runLoop = EditorRunLoop::instance();
        runLoop.unregisterWindow(window_);
        runLoop.unregisterWindow(plugParent_);
        XDestroyWindow(display_, window_);
        window_ = 0;
        plugParent_ = 0;
        view_->setFrame(nullptr);
        view_ = nullptr;
        return false;
    }

    XMapWindow(display_, plugParent_);
    XMapWindow(display_, window_);
    XRaiseWindow(display_, window_);
    XSync(display_, False);
    visible_ = true;
    return true;
}

void Vst3Editor::hide() {
    if (!window_) return;
    if (view_ && visible_) view_->onFocus(false);
    XUnmapWindow(display_, plugParent_);
    XUnmapWindow(display_, window_);
    XFlush(display_);
    visible_ = false;
}

bool Vst3Editor::createWindows(int width, int height, bool resizable) {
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
        if (!resizable) {
            hints->flags |= PMaxSize;
            hints->max_width = hints->min_width = width;
            hints->max_height = hints->min_height = height;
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

    EditorRunLoop& runLoop = EditorRunLoop::instance();
    runLoop.registerWindow(window_, [this](const XEvent& event) { onXEvent(event); });
    runLoop.registerWindow(plugParent_, [this](const XEvent& event) { onXEvent(event); });

    // The plugin embeds into plugParent_ from its own X11 connection, so the
    // server must have realised our windows before we hand over the id,
    // otherwise its XCreateWindow fails with BadWindow.
    XSync(display_, False);

    width_ = width;
    height_ = height;
    return true;
}

void Vst3Editor::onXEvent(const XEvent& event) {
    switch (event.type) {
        case ClientMessage:
            if (event.xclient.window == window_ &&
                static_cast<Atom>(event.xclient.data.l[0]) == wmDelete_) {
                hide();
            }
            break;
        case CreateNotify:
            // The plugin editor creates its window as a child of plugParent_.
            if (event.xcreatewindow.parent == plugParent_) {
                onChildWindowCreated(event.xcreatewindow.window);
            }
            break;
        case ConfigureNotify: {
            if (event.xconfigure.window != window_) break;
            const int width = event.xconfigure.width;
            const int height = event.xconfigure.height;
            if (width == width_ && height == height_) break;

            st::ViewRect rect{};
            rect.right = width;
            rect.bottom = height;
            if (view_) view_->checkSizeConstraint(&rect);
            const int constrainedWidth = rect.getWidth();
            const int constrainedHeight = rect.getHeight();

            width_ = constrainedWidth;
            height_ = constrainedHeight;
            if (constrainedWidth != width || constrainedHeight != height) {
                XResizeWindow(display_, window_, constrainedWidth, constrainedHeight);
            }
            XResizeWindow(display_, plugParent_, constrainedWidth, constrainedHeight);
            if (view_) view_->onSize(&rect);
            break;
        }
        case VisibilityNotify:
            // Fire once the WM has actually placed and exposed the window, then
            // raise/focus it ourselves. Raising before the WM maps the window
            // races its placement and the editor stays behind/unfocused until
            // the user moves it.
            if (event.xvisibility.window == window_ && !activated_) {
                activated_ = true;
                XRaiseWindow(display_, window_);
                const Window target = plugWindow_ ? plugWindow_ : window_;
                if (x11::windowIsFocusable(display_, target)) {
                    XSetInputFocus(display_, target, RevertToParent, CurrentTime);
                }
                XSync(display_, False);
            }
            break;
        case FocusIn:
            if (event.xfocus.window == window_ && view_ && visible_) {
                view_->onFocus(true);
                if (plugWindow_) {
                    sendXEmbedMessage(plugWindow_, 4 /*XEMBED_FOCUS_IN*/, 0, plugParent_, 0);
                }
            }
            break;
        case FocusOut:
            if (event.xfocus.window == window_ && view_ && visible_) {
                view_->onFocus(false);
                if (plugWindow_) {
                    sendXEmbedMessage(plugWindow_, 5 /*XEMBED_FOCUS_OUT*/, 0, plugParent_, 0);
                }
            }
            break;
        case DestroyNotify:
            if (event.xdestroywindow.window == plugWindow_) plugWindow_ = 0;
            EditorRunLoop::instance().unregisterWindow(event.xdestroywindow.window);
            break;
        default:
            break;
    }
}

void Vst3Editor::sendXEmbedMessage(Window target, long message, long detail, long data1,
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

void Vst3Editor::onChildWindowCreated(Window child) {
    // Juce and other toolkits rely on the XEMBED handshake to learn their
    // parent, size their editor and become active. Without it the editor
    // renders but never accepts input.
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

st::tresult PLUGIN_API Vst3Editor::resizeView(st::IPlugView* view, st::ViewRect* newSize) {
    if (!newSize || view != view_.get() || !window_) return st::kInvalidArgument;

    const int width = newSize->getWidth();
    const int height = newSize->getHeight();
    if (width == width_ && height == height_) return st::kResultTrue;

    width_ = width;
    height_ = height;
    XResizeWindow(display_, plugParent_, width, height);
    XResizeWindow(display_, window_, width, height);
    XFlush(display_);
    view_->onSize(newSize);
    return st::kResultTrue;
}

st::tresult PLUGIN_API Vst3Editor::queryInterface(const st::TUID iid, void** obj) {
    if (st::FUnknownPrivate::iidEqual(iid, st::IPlugFrame::iid) ||
        st::FUnknownPrivate::iidEqual(iid, st::FUnknown::iid)) {
        *obj = static_cast<st::IPlugFrame*>(this);
        return st::kResultTrue;
    }
    if (st::FUnknownPrivate::iidEqual(iid, xn::IRunLoop::iid)) {
        *obj = static_cast<xn::IRunLoop*>(&EditorRunLoop::instance());
        return st::kResultTrue;
    }
    *obj = nullptr;
    return st::kNoInterface;
}

Vst3Editor* createVst3Editor(vst::IEditController* controller) {
    if (!controller) return nullptr;
    return new Vst3Editor(st::IPtr<vst::IEditController>(controller));
}

void destroyVst3Editor(Vst3Editor* editor) {
    delete editor;
}

bool showVst3Editor(Vst3Editor* editor) {
    return editor && editor->show();
}

void hideVst3Editor(Vst3Editor* editor) {
    if (editor) editor->hide();
}

void pollVst3EditorEvents() {
    EditorRunLoop::instance().poll();
}

st::FUnknown* vst3PluginFactoryContext() {
    return static_cast<xn::IRunLoop*>(&EditorRunLoop::instance());
}

} // namespace mxr
