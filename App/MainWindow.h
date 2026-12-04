#pragma once

#include "UI/MenuBuilder.h"
#include "WindowSystem.h"
#include "UI/NavigationBar.h"

#include <memory>
#include <string>

class MIDIApp;
class UpdateChecker;
class Dialog;
class DiagnosisDialog;
class LoadingDialog;
class RenderVideoDialog;
class SettingsDialog;
class MessageDialog;
struct GLFWwindow;

struct WindowLaunchOptions
{
	std::string midi = "";
};

struct InputState
{
	// mouse
	int mouseButton = -1;
	bool mouseDown = false;
	bool mouseHold = false;
	bool mouseUp = false;

	// keyboard
	ImGuiKey key = ImGuiKey_None;
	bool ctrl = false;
	bool shift = false;
	bool alt = false;
	bool keyDown = false;
	bool keyHold = false;
	bool keyUp = false;
};

// No longer a window: it's the app shell that owns the WindowSystem, the main Window,
// the menu bar, and the dialogs. Public API is unchanged so MIDIApp doesn't care.
class MainWindow
{
public:
	MainWindow(const char* title);
	~MainWindow();
	void SetLaunchOptions(WindowLaunchOptions options) { this->options = std::move(options); }
	void Run();
	bool CanShowNavigationBar();
	bool IsFullscreen() { return mainWindow && mainWindow->IsFullscreen(); }
	void ToggleFullscreen();
	void SetTitleInfo(std::string midiName = "");
	GLFWwindow* GetInternalWindow() { return mainWindow ? mainWindow->Handle() : nullptr; }

	bool IsGLReady() const { return isGLReady; }
	int GetGLMajor() const { return windowSystem.GetGLMajor(); }
	int GetGLMinor() const { return windowSystem.GetGLMinor(); }
	bool HasGLVersion(int major, int minor) const { return windowSystem.HasGLVersion(major, minor); }

private:
	void InitializeAppResources(); // after GL is up
	void BuildMenuBar();
	void InitializeDialogs();
	void InitializeTheme();
	void LoadWindowIcon();
	void PostInit();
	void DetectInput();
	void RenderUI();

	// ---- member order matters: destroyed bottom-to-top ----
	// windowSystem first => destroyed LAST, so MIDIApp's GL resources are freed while the
	// context is still alive (before, glfwTerminate ran in ~MainWindow's body, i.e. before midiApp died)
	WindowSystem windowSystem;
	Window* mainWindow = nullptr;

	std::unique_ptr<MIDIApp> midiApp;
	std::unique_ptr<UpdateChecker> updateChecker;
	WindowLaunchOptions options{};
	MenuBuilder menuBuilder;

	std::string title = "Window";
	std::string titleInfo = "No MIDI Loaded";
	bool isGLReady = false;

	// dialogs: plain members, no registry / dynamic_cast lookup
	std::unique_ptr<DiagnosisDialog> diagnosisDialog;
	std::unique_ptr<LoadingDialog> loadingDialog;
	std::unique_ptr<RenderVideoDialog> renderVideoDialog;
	std::unique_ptr<SettingsDialog> settingsDialog;
	std::unique_ptr<MessageDialog> messageDialog;
};