#pragma once

#include "imgui.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct GLFWwindow;
struct ImGuiContext;
class WindowSystem;

// placeholder: put whatever per-window UI state you keep here
struct UiState
{
};

struct WindowState
{
	int width = 800, height = 600;
	std::string title = "Window";
	bool modal = false;         // blocks input to its ancestors while open
	bool resizable = true;
	bool vsync = false;         // only the main window should vsync, or N windows = N vblank waits
	bool fitToContent = false;  // OS window size follows the ImGui content (auto-sizing dialogs)
	bool rootPanel = true;      // wrap content in a borderless full-window ImGui panel and clear the
	// framebuffer. main window sets this to false: the renderer owns it
	UiState uiState;
};

// one GLFWwindow + one ImGuiContext. created only through WindowSystem::OpenWindow
class Window
{
public:
	~Window();
	Window(const Window&) = delete;
	Window& operator=(const Window&) = delete;

	WindowState state;

	// --- frame ---------------------------------------------------------------
	// split primitives (the main window needs these for render-to-video mode)
	void BeginFrame(ImVec2 displaySizeOverride = ImVec2(0, 0));
	void EndFrame(bool draw = true); // ImGui::Render(), and draw it if `draw`
	void Present();                  // swap buffers

	// the whole thing in one go (what child windows use)
	void UpdateAndRender(const std::function<void()>& ui);

	// --- config --------------------------------------------------------------
	void SetContent(std::function<void()> fn) { content = std::move(fn); }
	void SetOnResize(std::function<void(int, int)> fn) { onResize = std::move(fn); }
	void SetOnClosed(std::function<void()> fn) { onClosed = std::move(fn); }

	// --- control -------------------------------------------------------------
	void MakeCurrent(); // GL context + ImGui context
	void Close();
	bool ShouldClose() const;
	const std::string& GetTitle();
	void SetTitle(const std::string& title);
	void Focus();
	bool IsFocused() const;
	void SetVSync(bool enabled);
	void ToggleFullscreen(); // borderless, like before
	bool IsFullscreen() const { return fullscreen; }
	void CenterOnParent();

	GLFWwindow* Handle() const { return handle; }
	ImGuiContext* Context() const { return ctx; }
	Window* Parent() const { return parent; }
	bool IsMain() const { return isMain; }

private:
	friend class WindowSystem;
	Window(WindowSystem* system, GLFWwindow* handle, WindowState state, Window* parent, bool isMain);

	void ApplyFitSize(ImVec2 wanted);
	void NotifyClosed();

	WindowSystem* system;
	GLFWwindow* handle;
	ImGuiContext* ctx = nullptr;
	Window* parent;
	bool isMain;
	bool shown;
	int framesRendered = 0;
	ImVec4 rootBg{ 0, 0, 0, 1 };

	std::function<void()> content;
	std::function<void(int, int)> onResize;
	std::function<void()> onClosed;

	bool fullscreen = false;
	int lastX = 0, lastY = 0, lastW = 0, lastH = 0;
};

class WindowSystem
{
public:
	// glfwInit + shared font atlas. the GL context (and glad) come up with the first window
	WindowSystem();
	~WindowSystem();

	// first window ever opened is the main window. named OpenWindow (not CreateWindow)
	// because windows.h #defines CreateWindow to CreateWindowA/W
	Window* OpenWindow(WindowState state, Window* parent = nullptr);

	void PollEvents();     // glfwPollEvents + keeps focus on modal windows
	void UpdateChildren(); // renders every non-main window, then reaps closed ones

	Window* GetMain() const { return windows.empty() ? nullptr : windows[0].get(); }
	bool IsBlocked(const Window* w) const; // true if w has an open modal descendant
	ImFontAtlas* GetSharedAtlas() { return mainAtlas; }
	void SetDefaultIcon(int width, int height, const unsigned char* rgba);

	int GetGLMajor() const { return glMajor; }
	int GetGLMinor() const { return glMinor; }
	bool HasGLVersion(int major, int minor) const
	{
		return glMajor > major || (glMajor == major && glMinor >= minor);
	}

private:
	friend class Window;

	Window* GetBlockingModal(const Window* w) const;
	ImGuiStyle CopyMainStyle() const;
	void ApplyIcon(Window& w);
	void ReapClosed();

	// declared first => destroyed last (contexts reference it)
	ImFontAtlas* mainAtlas = nullptr;

	std::vector<std::unique_ptr<Window>> windows; // [0] = main; parents always precede their children

	bool initialized = false;
	int glMajor = 0, glMinor = 0;
	std::string glslVersion;

	std::vector<unsigned char> iconPixels;
	int iconW = 0, iconH = 0;
};