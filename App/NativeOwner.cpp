#include "NativeOwner.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#if defined(_WIN32)
#include <windows.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#elif defined(__linux__)
#define GLFW_EXPOSE_NATIVE_X11
#endif
#include <GLFW/glfw3native.h>
#ifdef __linux__
#include <X11/Xlib.h>
#endif

void SetNativeOwner(GLFWwindow* child, GLFWwindow* parent)
{
#if defined(_WIN32)
	SetWindowLongPtr(glfwGetWin32Window(child), GWLP_HWNDPARENT,
		(LONG_PTR)glfwGetWin32Window(parent));
#elif defined(__linux__)
	if (glfwGetPlatform() == GLFW_PLATFORM_X11) // GLFW 3.4+
		XSetTransientForHint(glfwGetX11Display(), glfwGetX11Window(child),
			glfwGetX11Window(parent));
#endif
}