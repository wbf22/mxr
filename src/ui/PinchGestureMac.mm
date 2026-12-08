#include "ui/PinchGesture.h"

#import <Cocoa/Cocoa.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include <algorithm>

namespace mxr {

namespace {

id g_monitor = nil;
double g_zoomFactor = 1.0;

} // namespace

void startPinchMonitor(GLFWwindow* window) {
    if (g_monitor) return;
    NSWindow* target = glfwGetCocoaWindow(window);
    // Local monitors run on the main thread while GLFW polls for events, so the
    // factor needs no synchronization. Filtering by window leaves pinches inside
    // plugin editor windows to the plugin.
    g_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskMagnify
                                                      handler:^NSEvent*(NSEvent* event) {
        if (event.window != target) return event;
        g_zoomFactor *= std::max(0.01, 1.0 + static_cast<double>(event.magnification));
        return nil;
    }];
}

void stopPinchMonitor() {
    if (!g_monitor) return;
    [NSEvent removeMonitor:g_monitor];
    g_monitor = nil;
}

double takePinchZoomFactor() {
    const double factor = g_zoomFactor;
    g_zoomFactor = 1.0;
    return factor;
}

} // namespace mxr
