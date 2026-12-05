#pragma once

#include <X11/Xlib.h>

#include <cstdio>

namespace mxr {
namespace x11 {

using ErrorHandlerFn = int (*)(Display*, XErrorEvent*);

inline ErrorHandlerFn& previousErrorHandler() {
    static ErrorHandlerFn handler = nullptr;
    return handler;
}

inline int logXError(Display* display, XErrorEvent* event) {
    if (previousErrorHandler()) previousErrorHandler()(display, event);
    if (event) {
        char text[256] = {};
        XGetErrorText(display, event->error_code, text, sizeof(text));
        std::fprintf(stderr, "mxr: X error: %s (opcode %u, serial %lu)\n", text,
                     static_cast<unsigned>(event->request_code), event->serial);
    }
    return 0;
}

// Xlib's error handler is global across connections and its default handler
// calls exit(), so install ours once per process before any plugin editor can
// issue a request against an asynchronously created window.
inline void installErrorHandler(Display* display) {
    static bool installed = false;
    if (!display || installed) return;
    previousErrorHandler() = XSetErrorHandler(logXError);
    installed = true;
}

// XSetInputFocus raises BadMatch unless the target is a viewable InputOutput
// window, which plugin editors only are after they map their child window.
inline bool windowIsFocusable(Display* display, Window window) {
    if (!display || !window) return false;
    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display, window, &attributes) == 0) return false;
    return attributes.map_state == IsViewable && attributes.c_class == InputOutput;
}

} // namespace x11
} // namespace mxr
