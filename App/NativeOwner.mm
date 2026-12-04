// for apple/mac osx support... i dunno

#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#import <Cocoa/Cocoa.h>

void SetNativeOwner(GLFWwindow* child, GLFWwindow* parent)
{
	[glfwGetCocoaWindow(parent) addChildWindow:glfwGetCocoaWindow(child) ordered:NSWindowAbove];
}