#pragma once

struct GLFWwindow;

namespace mxr {

// GLFW does not report trackpad pinches, so on macOS these listen for them
// natively. Elsewhere the factor stays at 1 and pinching does nothing.
#if defined(__APPLE__)
void startPinchMonitor(GLFWwindow* window);
void stopPinchMonitor();
// The zoom factor accumulated since the last call; 1 when there was no pinch.
double takePinchZoomFactor();
#else
inline void startPinchMonitor(GLFWwindow*) {}
inline void stopPinchMonitor() {}
inline double takePinchZoomFactor() { return 1.0; }
#endif

} // namespace mxr
