#include "WindowSystem.h"

#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "imgui_internal.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <glad/glad.h>

#include "NativeOwner.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace
{
	// restores whichever GL + ImGui context was current
	struct ScopedContext
	{
		GLFWwindow* gl = glfwGetCurrentContext();
		ImGuiContext* im = ImGui::GetCurrentContext();
		bool active = true;
		void Release() { active = false; }
		~ScopedContext()
		{
			if (!active) return;
			glfwMakeContextCurrent(gl);
			ImGui::SetCurrentContext(im);
		}
	};

	constexpr const int FIT_SIZE_FRAMES = 3;
}

// ============================================================================
// Window
// ============================================================================

Window::Window(WindowSystem* system, GLFWwindow* handle, WindowState st, Window* parent, bool isMain)
	: state(std::move(st)), system(system), handle(handle), parent(parent), isMain(isMain), shown(isMain)
{
	glfwSetWindowUserPointer(handle, this);
	glfwSetFramebufferSizeCallback(handle, [](GLFWwindow* h, int w, int hgt)
		{
			auto* self = static_cast<Window*>(glfwGetWindowUserPointer(h));
			if (!self) return;
			GLFWwindow* prev = glfwGetCurrentContext();
			glfwMakeContextCurrent(h);
			glViewport(0, 0, w, hgt);
			if (self->onResize) self->onResize(w, hgt);
			glfwMakeContextCurrent(prev);
		});

	glfwMakeContextCurrent(handle);
	glfwSwapInterval(state.vsync ? 1 : 0);

	IMGUI_CHECKVERSION();
	ctx = ImGui::CreateContext(isMain ? nullptr : system->mainAtlas);
	ImGui::SetCurrentContext(ctx);
	if (isMain) system->mainAtlas = ImGui::GetIO().Fonts;

	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	if (!isMain) io.IniFilename = nullptr; // one ini file, owned by the main window

	ImGui_ImplGlfw_InitForOpenGL(handle, true);
	ImGui_ImplOpenGL3_Init(system->glslVersion.c_str());
}

Window::~Window()
{
	glfwSetFramebufferSizeCallback(handle, nullptr);
	glfwSetWindowUserPointer(handle, nullptr);
	onResize = nullptr;
	onClosed = nullptr;
	content = nullptr;

	glfwMakeContextCurrent(handle);
	ImGui::SetCurrentContext(ctx);
	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplGlfw_Shutdown();
	ImGui::DestroyContext(ctx);
	glfwDestroyWindow(handle);
	// whoever destroyed us (WindowSystem) makes the main window current again
	glfwMakeContextCurrent(nullptr);
	ImGui::SetCurrentContext(nullptr);
}

void Window::MakeCurrent()
{
	glfwMakeContextCurrent(handle);
	ImGui::SetCurrentContext(ctx);
}

void Window::BeginFrame(ImVec2 displaySizeOverride)
{
	MakeCurrent();

	// themes are applied to the *current context's* style, so children copy the main one
	if (!isMain) ImGui::GetStyle() = system->CopyMainStyle();

	ImGui_ImplOpenGL3_NewFrame();
	ImGui_ImplGlfw_NewFrame();

	ImGuiIO& io = ImGui::GetIO();
	if (displaySizeOverride.x > 0.f && displaySizeOverride.y > 0.f)
		io.DisplaySize = displaySizeOverride;

	// modal emulation: the blocked window ignores the mouse (keyboard is the app's job, see DetectInput)
	if (system->IsBlocked(this)) io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
	else io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;

	ImGui::NewFrame();
}

void Window::EndFrame(bool draw)
{
	ImGui::Render();
	if (!draw) return;

	if (state.rootPanel)
	{
		int w, h;
		glfwGetFramebufferSize(handle, &w, &h);
		glViewport(0, 0, w, h);
		glClearColor(rootBg.x, rootBg.y, rootBg.z, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void Window::Present()
{
	glfwSwapBuffers(handle);
}

void Window::UpdateAndRender(const std::function<void()>& ui)
{
	BeginFrame();

	ImVec4 bg{};
	ImVec2 wanted(0, 0);
	if (state.rootPanel)
	{
		ImGuiWindowFlags flags =
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
			ImGuiWindowFlags_NoResize;

		ImGuiViewport* vp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(vp->Pos);
		ImGui::SetNextWindowSize(vp->Size);

		const ImGuiStyle& st = ImGui::GetStyle();
		ImVec4 w = st.Colors[ImGuiCol_WindowBg];
		ImVec4 c = st.Colors[ImGuiCol_ChildBg];
		bg = ImVec4(w.x + (c.x - w.x) * c.w, w.y + (c.y - w.y) * c.w,
			w.z + (c.z - w.z) * c.w, 1.0f);

		rootBg = bg;
		ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));

		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::Begin("##root", nullptr, flags);
		ImGui::PopStyleVar(2);

		if (ui) ui();
		ImGuiWindow* win = ImGui::GetCurrentWindow();
		wanted = ImVec2(win->ContentSize.x + st.WindowPadding.x * 2.0f,
						win->ContentSize.y + st.WindowPadding.y * 2.0f);
		ImGui::End();

		ImGui::PopStyleColor(2);
	}
	else if (ui)
	{
		ui();
	}

	EndFrame();
	if (state.fitToContent) ApplyFitSize(wanted);
	else if (!shown && ++framesRendered >= FIT_SIZE_FRAMES) { glfwShowWindow(handle); shown = true; }
	Present();
}

void Window::ApplyFitSize(ImVec2 wanted)
{
	int w, h;
	glfwGetWindowSize(handle, &w, &h);
	
	int maxH = 4000;
	if (GLFWmonitor* m = glfwGetPrimaryMonitor())
		if (const GLFWvidmode* vm = glfwGetVideoMode(m)) maxH = vm->height - 100;

	int nw = std::clamp((int)std::ceil(wanted.x), 300, 720);
	int nh = std::clamp((int)std::ceil(wanted.y), 100, maxH);
	if (nw != w || nh != h)
	{
		glfwSetWindowSize(handle, nw, nh);
		if (!shown) CenterOnParent();
	}

	if (!shown && ++framesRendered >= FIT_SIZE_FRAMES)
	{
		glfwShowWindow(handle);
		shown = true;
	}
}

void Window::Close() { glfwSetWindowShouldClose(handle, GLFW_TRUE); }
bool Window::ShouldClose() const { return glfwWindowShouldClose(handle); }

const std::string& Window::GetTitle()
{
	return state.title;
}

void Window::SetTitle(const std::string& title)
{
	state.title = title;
	glfwSetWindowTitle(handle, title.c_str());
}

void Window::Focus()
{
	if (!shown) return;
	glfwFocusWindow(handle);
}

bool Window::IsFocused() const { return glfwGetWindowAttrib(handle, GLFW_FOCUSED) != 0; }

void Window::SetVSync(bool enabled)
{
	state.vsync = enabled;
	ScopedContext restore;
	glfwMakeContextCurrent(handle);
	glfwSwapInterval(enabled ? 1 : 0);
}

void Window::ToggleFullscreen()
{
	if (!fullscreen)
	{
		glfwGetWindowPos(handle, &lastX, &lastY);
		glfwGetWindowSize(handle, &lastW, &lastH);

		GLFWmonitor* monitor = glfwGetPrimaryMonitor();
		const GLFWvidmode* mode = glfwGetVideoMode(monitor);

		glfwSetWindowAttrib(handle, GLFW_DECORATED, GLFW_FALSE);
		glfwSetWindowPos(handle, 0, 0);
		glfwSetWindowSize(handle, mode->width, mode->height);
	}
	else
	{
		glfwSetWindowAttrib(handle, GLFW_DECORATED, GLFW_TRUE);
		glfwSetWindowPos(handle, lastX, lastY);
		glfwSetWindowSize(handle, lastW, lastH);
	}
	fullscreen = !fullscreen;
}

void Window::CenterOnParent()
{
	if (!parent) return;
	int px, py, pw, ph, w, h;
	glfwGetWindowPos(parent->handle, &px, &py);
	glfwGetWindowSize(parent->handle, &pw, &ph);
	glfwGetWindowSize(handle, &w, &h);
	glfwSetWindowPos(handle, px + (pw - w) / 2, py + (ph - h) / 2);
}

void Window::NotifyClosed()
{
	if (!onClosed) return;
	auto cb = std::move(onClosed);
	onClosed = nullptr;
	cb();
}

// ============================================================================
// WindowSystem
// ============================================================================

WindowSystem::WindowSystem()
{
	initialized = glfwInit() == GLFW_TRUE;
	if (!initialized) std::cerr << "Failed to initialize GLFW" << std::endl;
}

WindowSystem::~WindowSystem()
{
	// children first, main last
	while (!windows.empty()) windows.pop_back();
	if (initialized) glfwTerminate();
}

Window* WindowSystem::OpenWindow(WindowState state, Window* parent)
{
	if (!initialized) return nullptr;

	ScopedContext restore;
	const bool first = windows.empty();
	if (first) restore.Release(); // nothing to restore; the new window stays current

	GLFWwindow* share = first ? nullptr : windows[0]->handle;
	GLFWwindow* handle = nullptr;

	glfwDefaultWindowHints();
	glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
	glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
	glfwWindowHint(GLFW_RESIZABLE, state.resizable ? GLFW_TRUE : GLFW_FALSE);
	glfwWindowHint(GLFW_VISIBLE, first ? GLFW_TRUE : GLFW_FALSE); // children show after sizing

	if (first)
	{
		// try the highest to lowest; first one the driver accepts wins
		struct Attempt { int major, minor; };
		static constexpr Attempt attempts[] = { { 4, 3 }, { 4, 2 }, { 4, 1 }, { 4, 0 }, { 3, 3 } };
		for (const auto& a : attempts)
		{
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, a.major);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, a.minor);
			handle = glfwCreateWindow(state.width, state.height, state.title.c_str(), nullptr, nullptr);
			if (handle) { glMajor = a.major; glMinor = a.minor; break; }
		}
		if (!handle)
		{
			std::cerr << "Failed to create GLFW window (no supported OpenGL context, need 3.3+)" << std::endl;
			return nullptr;
		}

		glfwMakeContextCurrent(handle);
		if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress))
		{
			std::cerr << "Failed to load OpenGL functions" << std::endl;
			glfwDestroyWindow(handle);
			glfwMakeContextCurrent(nullptr);
			return nullptr;
		}
		glslVersion = "#version " + std::to_string(glMajor * 100 + glMinor * 10); // 4.3 -> "#version 430"
	}
	else
	{
		glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, glMajor);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, glMinor);
		handle = glfwCreateWindow(state.width, state.height, state.title.c_str(), nullptr, share);
		if (!handle)
		{
			std::cerr << "Failed to create GLFW sub-window" << std::endl;
			return nullptr;
		}
	}

	windows.push_back(std::unique_ptr<Window>(new Window(this, handle, std::move(state), parent, first)));
	Window* w = windows.back().get();

	if (!first) SetNativeOwner(w->handle, parent->handle);

	ApplyIcon(*w);
	if (!first) w->CenterOnParent();
	return w;
}

void WindowSystem::PollEvents()
{
	glfwPollEvents();

	// no native modality in GLFW: if the user clicks a blocked window, bounce focus to the modal
	for (auto& w : windows)
	{
		if (!w->IsFocused()) continue;
		if (Window* modal = GetBlockingModal(w.get())) modal->Focus();
	}
}

void WindowSystem::UpdateChildren()
{
	// index loop: content callbacks may open more windows (vector may grow)
	for (size_t i = 1; i < windows.size(); ++i)
	{
		Window* w = windows[i].get();
		if (!w->ShouldClose()) w->UpdateAndRender(w->content);
	}
	ReapClosed();
}

void WindowSystem::ReapClosed()
{
	if (windows.empty()) return;

	// closing a window closes its descendants (parents precede children in the vector)
	for (auto& w : windows)
		if (w->parent && w->parent->ShouldClose()) w->Close();

	// never reap the main window (index 0); the app loop owns its lifetime
	for (size_t i = windows.size(); i-- > 1;)
	{
		if (!windows[i]->ShouldClose()) continue;
		windows[i]->NotifyClosed();
		windows.erase(windows.begin() + i);
	}
	windows[0]->MakeCurrent();
}

Window* WindowSystem::GetBlockingModal(const Window* w) const
{
	Window* found = nullptr;
	for (auto& m : windows)
	{
		if (!m->state.modal || m->ShouldClose()) continue;
		for (const Window* p = m->parent; p; p = p->parent)
		{
			if (p == w) { found = m.get(); break; } // later windows win => topmost modal
		}
	}
	return found;
}

bool WindowSystem::IsBlocked(const Window* w) const
{
	return GetBlockingModal(w) != nullptr;
}

ImGuiStyle WindowSystem::CopyMainStyle() const
{
	ScopedContext restore;
	ImGui::SetCurrentContext(windows[0]->ctx);
	return ImGui::GetStyle();
}

void WindowSystem::SetDefaultIcon(int width, int height, const unsigned char* rgba)
{
	iconW = width;
	iconH = height;
	iconPixels.assign(rgba, rgba + (size_t)width * height * 4);
	for (auto& w : windows) ApplyIcon(*w);
}

void WindowSystem::ApplyIcon(Window& w)
{
	if (iconPixels.empty()) return;
	GLFWimage img;
	img.width = iconW;
	img.height = iconH;
	img.pixels = iconPixels.data();
	glfwSetWindowIcon(w.handle, 1, &img);
}