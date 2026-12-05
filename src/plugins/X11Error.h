#pragma once

#include <X11/Xlib.h>

#include <cstdio>

namespace mxr {
namespace x11 {

// Xlib's default error handler calls exit(), so a stray BadWindow from a plugin
// GUI would take the whole DAW down. This handler logs and returns, keeping the
// process alive. It deliberately does not chain to a previously installed
// handler, which may itself be libX11's exit()-on-error default.
inline int logXError(Display* display, XErrorEvent* event) {
    if (event) {
        char text[256] = {};
        XGetErrorText(display, event->error_code, text, sizeof(text));
        std::fprintf(stderr, "mxr: X error: %s (opcode %u.%u, serial %lu)\n", text,
                     static_cast<unsigned>(event->request_code),
                     static_cast<unsigned>(event->minor_code), event->serial);
    }
    return 0;
}

// XSetErrorHandler is process-global, and plugin GUI toolkits (JUCE, LSP, ...)
// routinely call it for their own connections, clobbering ours and restoring
// libX11's default exit()-on-error handler. Re-assert ours before dispatching
// plugin events and before issuing our own requests against plugin windows.
inline void ensureErrorHandler() { XSetErrorHandler(logXError); }

// Kept for existing call sites; the handler is process-global, so the display is
// only checked for validity here.
inline void installErrorHandler(Display* display) {
    if (!display) return;
    ensureErrorHandler();
}

// XSetInputFocus raises BadMatch unless the target is a viewable InputOutput
// window, which plugin editors only are after they map their child window.
inline bool windowIsFocusable(Display* display, Window window) {
    if (!display || !window) return false;
    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display, window, &attributes) == 0) return false;
    return attributes.map_state == IsViewable && attributes.c_class == InputOutput;
}

// Best-effort existence check for a window id that may have been destroyed by a
// plugin (its DestroyNotify can still be queued). Lets XEmbed sends skip stale
// child ids instead of provoking a BadWindow.
inline bool windowExists(Display* display, Window window) {
    if (!display || !window) return false;
    XWindowAttributes attributes{};
    return XGetWindowAttributes(display, window, &attributes) != 0;
}

// Raise and activate a top-level editor window through the window manager.
// XRaiseWindow alone is not enough: a window-managed top-level is restacked by
// the WM according to _NET_ACTIVE_WINDOW, so we must ask it to make the window
// active too. The request comes from the same application, so WMs permit it
// despite focus-stealing prevention.
inline void activateWindow(Display* display, Window window) {
    if (!display || !window) return;
    XRaiseWindow(display, window);

    const Atom netActiveWindow = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    if (netActiveWindow == None) return;

    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = window;
    event.xclient.message_type = netActiveWindow;
    event.xclient.format = 32;
    event.xclient.data.l[0] = 1; // source indication: application
    event.xclient.data.l[1] = CurrentTime;
    event.xclient.data.l[2] = 0; // currently active window
    XSendEvent(display, DefaultRootWindow(display), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &event);
    XFlush(display);
}

} // namespace x11
} // namespace mxr
