#include "MainWindow.h"
#include "MIDIApp.h"
#include "Diagnosis/DiagnosisDialog.h"
#include "Dialog/LoadingDialog.h"
#include "Dialog/RenderVideoDialog.h"
#include "Dialog/SettingsDialog.h"
#include "Dialog/MessageDialog.h"
#include "imgui.h"
#include "Render/Renderer/PrimitiveShaders.h"
#include "Fonts.h"
#include <iostream>
#include <thread>
#include <chrono>
#include "nfd.h"
#include "Comet.h"
#include "UI/Themes/Themes.h"
#include "Config/MIDIPlayerConfig.h"
#include "UpdateChecker.h"
#include "App/Localization/Localization.h"
#include <format>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include "stb_image.h"

#include "icon32.hpp"

#include "Debug/Logger.h"

namespace
{
	// REFACTOR: one caller per translation unit, matching the WindowSystem/Localization convention.
	static inline Logger::LogCaller logger = Logger::GetCaller("MainWindow");
}

MainWindow::MainWindow(const char* title)
{
	this->title = std::string(title);
	// REFACTOR: one Debug line per construction step so a hung/failed startup can be localised.
	logger.Debug("MainWindow init: update checker");
	updateChecker = std::make_unique<UpdateChecker>();
	logger.Debug("MainWindow init: MIDIApp");
	midiApp = std::make_unique<MIDIApp>(this);

	// glfw + GL + glad + ImGui context + backends all happen inside OpenWindow
	MIDIPlayerConfig* cfg = midiApp->GetConfig();
	WindowState state;
	state.title = this->title;
	state.width = cfg->render.GetWidth();
	state.height = cfg->render.GetHeight();
	state.rootPanel = false; // the renderer owns the main framebuffer

	logger.Debug("MainWindow init: opening the main window (GLFW + GL + glad + ImGui)");
	mainWindow = windowSystem.OpenWindow(std::move(state));
	if (!mainWindow)
	{
		// REFACTOR: was an stderr print; routed through the logger like every other startup failure.
		logger.Error("Failed to create the main window - startup aborted");
		return;
	}
	mainWindow->SetOnResize([this](int w, int h) { midiApp->OnResize(w, h); });

	// these need a current ImGui context, which now exists
	logger.Debug("MainWindow init: themes");
	CometDefaultThemes::InitializeDefaultThemes();
	InitializeTheme();
	logger.Debug("MainWindow init: font atlas");
	midiApp->BuildFontAtlas(); // builds into the shared atlas (main context is current)

	logger.Debug("MainWindow init: dialogs");
	InitializeDialogs();
	logger.Debug("MainWindow init: menu bar");
	BuildMenuBar();
	logger.Debug("MainWindow init: app resources");
	InitializeAppResources();

#ifdef COMET_DEBUG
	// REFACTOR: replaces a raw stdout print; Debug verbosity is now controlled by Logger::Threshold().
	logger.Debug("GL version: {}", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
#endif

	PostInit();
}

MainWindow::~MainWindow()
{
	if (mainWindow)
	{
		mainWindow->SetOnResize(nullptr);
		mainWindow->MakeCurrent(); // midiApp's GL objects are freed right after this body
	}
}

void MainWindow::InitializeDialogs()
{
	diagnosisDialog = std::make_unique<DiagnosisDialog>(midiApp.get());
	loadingDialog = std::make_unique<LoadingDialog>(midiApp.get());
	renderVideoDialog = std::make_unique<RenderVideoDialog>(midiApp.get());
	settingsDialog = std::make_unique<SettingsDialog>(midiApp.get());
	messageDialog = std::make_unique<MessageDialog>(midiApp->GetLocalization());

	for (Dialog* d : std::initializer_list<Dialog*>{
		diagnosisDialog.get(), loadingDialog.get(), renderVideoDialog.get(),
		settingsDialog.get(), messageDialog.get() })
	{
		d->Attach(&windowSystem, mainWindow);
	}
}

void MainWindow::BuildMenuBar()
{
	menuBuilder = MenuBuilder();

	Localization* localization = midiApp->GetLocalization();

	SubMenu& fileMenu = menuBuilder.CreateMenu(TRANSLATE("menu.file"));
	fileMenu.AddItem(new MenuButton(TRANSLATE("menu.file.open"), [this]() {
		std::string outPath;
		Utils::ChooseFile(outPath, "mid");
		if (outPath.empty()) return;
		this->midiApp->LoadMIDI(outPath.c_str());
		this->loadingDialog->Open();
		}));
	fileMenu.AddItem(new MenuButton(TRANSLATE("menu.file.render"), [this]() {
		this->renderVideoDialog->Open();
		}));
	fileMenu.AddItem(new MenuButton(TRANSLATE("menu.file.diagnose"), [this]() {
		this->diagnosisDialog->Open();
		}));
	fileMenu.AddItem(new MenuButton(TRANSLATE("menu.file.screenshot"), [this]() {
		std::cout << "Will be implemented soon" << std::endl;
		}));
	fileMenu.AddItem(new MenuButton(TRANSLATE("menu.file.quit"), [this]() { mainWindow->Close(); }));

	SubMenu& playMenu = menuBuilder.CreateMenu(TRANSLATE("menu.play"));
	playMenu.AddItem(new MenuButton(TRANSLATE("menu.play.stop"), [this]() {
		auto timer = midiApp->GetTimer();
		timer->Stop();
		}));
	playMenu.AddItem(new MenuButton(TRANSLATE("menu.play.unload"), [this]() {
		auto timer = midiApp->GetTimer();
		timer->Stop();
		midiApp->UnloadMIDI();
		}));

	SubMenu& viewMenu = menuBuilder.CreateMenu(TRANSLATE("menu.view"));
	viewMenu.AddItem(new MenuCheckbox(TRANSLATE("menu.view.counter"), &(midiApp->GetConfig()->render.showCounter)));

	SubMenu& optionMenu = menuBuilder.CreateMenu(TRANSLATE("menu.options"));
	optionMenu.AddItem(new MenuButton(TRANSLATE("menu.options.settings"), [this]() {
		this->settingsDialog->Open();
		}));
	SubMenu& helpMenu = menuBuilder.CreateMenu(TRANSLATE("menu.help"));
	helpMenu.AddItem(new MenuButton(TRANSLATE("menu.help.kofi"), [this]() {
		Utils::OpenURL("https://ko-fi.com/ponluxime");
		}));
	helpMenu.AddItem(new MenuButton(TRANSLATE("menu.help.update"), [this, localization]() {
		if (!this->updateChecker) return;

		auto result = this->updateChecker->CheckForUpdate();
		auto* msgDlg = this->messageDialog.get();
		if (!msgDlg) return;

		switch (result.status)
		{
		case UpdateChecker::UPDATE_AVAILABLE:
		{
			std::string msg = std::vformat(
				TRANSLATE("dialog.update.available.content"),
				std::make_format_args(result.retrievedVersion.ToString())
			);
			msgDlg->Open("dialog.update.available.title", msg, MessageDialog::ButtonType::YesNo, [result](MessageDialog::Result res)
				{
					if (res == MessageDialog::Result::Yes)
					{
						Utils::OpenURL(result.githubUrl);
					}
				});
			break;
		}
		case UpdateChecker::UP_TO_DATE:
		{
			msgDlg->Open("dialog.update.synced.title",
				TRANSLATE("dialog.update.synced.content"),
				MessageDialog::ButtonType::OK);
			break;
		}
		case UpdateChecker::CHECK_ERROR:
		{
			msgDlg->Open("dialog.update.error.title",
				TRANSLATE("dialog.update.error.content"),
				MessageDialog::ButtonType::OK);
			break;
		}
		}
		}));
}

void MainWindow::InitializeAppResources()
{
#ifdef COMET_DEBUG
	// REFACTOR: Debug-level logging replaces the raw stdout behind COMET_DEBUG; verbosity is now
	// controlled at runtime by Logger::Threshold() instead of a compile flag.
	logger.Debug("Loading app resources");
#endif
	LoadWindowIcon();
	InitPrimitiveShaders();
	midiApp->LoadResources();
#ifdef COMET_DEBUG
	logger.Debug("App resources loaded");
#endif
}

void MainWindow::LoadWindowIcon()
{
	int w = 0, h = 0;
	unsigned char* pixels = stbi_load_from_memory(
		icon32_png_data,
		static_cast<int>(icon32_png_size),
		&w, &h, nullptr, 4);

	if (pixels)
	{
		windowSystem.SetDefaultIcon(w, h, pixels); // applies to the main window and every dialog window
		stbi_image_free(pixels);
	}
	else
	{
		// REFACTOR: a corrupt/empty embedded PNG used to be ignored silently. Non-fatal: Warn only.
		logger.Warn("Failed to decode the embedded window icon ({} bytes) - continuing without an icon",
			icon32_png_size);
	}
}

void MainWindow::PostInit()
{
	mainWindow->SetVSync(midiApp->GetConfig()->render.GetVSync());
	SetTitleInfo();
	isGLReady = true;
}

void MainWindow::SetTitleInfo(std::string midiName)
{
	Localization* localization = midiApp->GetLocalization();
	titleInfo = midiName.empty() ? TRANSLATE("title.nomidi") : midiName;
	mainWindow->SetTitle(title + " | " + titleInfo);
}

void MainWindow::Run()
{
	// launch options
	if (!options.midi.empty())
	{
		midiApp->LoadMIDI(options.midi.c_str());
		loadingDialog->Open();
	}

	while (!mainWindow->ShouldClose())
	{
		double frameStartTime = glfwGetTime();

		windowSystem.PollEvents();
		if (midiApp->WasLocalizationDirty())
		{
			BuildMenuBar();
			SetTitleInfo(midiApp->GetLastLoadedMIDIName());
		}

		midiApp->ApplyPendingRenderer();

		if (!midiApp->IsRendering())
		{
			mainWindow->BeginFrame();
			DetectInput();

			midiApp->RunFrame();
			RenderUI();

			mainWindow->EndFrame();
			mainWindow->Present();

			// dialogs are their own windows now: they render after the main one,
			// and leave the main window's GL/ImGui context current when done
			windowSystem.UpdateChildren();

			MIDIPlayerConfig* config = midiApp->GetConfig();
			if (config->render.GetFPSLimit() >= 15)
			{
				double targetFrameTime = 1.0 / config->render.GetFPSLimit();
				double elapsedFrameTime = glfwGetTime() - frameStartTime;

				if (elapsedFrameTime < targetFrameTime)
				{
					double timeToSleep = targetFrameTime - elapsedFrameTime;
					std::this_thread::sleep_for(std::chrono::duration<double>(timeToSleep));
				}
			}
		}
		else
		{
			// render-to-video: the main window runs at the video's resolution...
			const auto& settings = midiApp->GetCurrentRenderSettings();
			mainWindow->BeginFrame(ImVec2((float)settings.width, (float)settings.height));

			midiApp->RunFrame();
			if (!midiApp->IsRendering())
			{
				ImGui::EndFrame();
				windowSystem.UpdateChildren();
				continue;
			}

			mainWindow->EndFrame(false); // ImGui::Render() only
			// bake note counter into frame, etc.
			midiApp->CaptureFrame();
			mainWindow->Present();

			// ...and the old "second NewFrame/Render pass just for dialogs, after the capture"
			// is gone: the progress dialog is a separate window, so it can never end up in a captured frame
			windowSystem.UpdateChildren();
		}
	}
}

bool MainWindow::CanShowNavigationBar()
{
	MIDIPlayerConfig* config = midiApp->GetConfig();

	if (!IsFullscreen() && !config->navigation.alwaysHideBar) return true;

	double mouseY;
	glfwGetCursorPos(mainWindow->Handle(), nullptr, &mouseY);

	bool isMenuOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
	auto* navBar = midiApp->GetNavigationBar();
	if (mouseY < navBar->GetPosition().y + navBar->GetResolution().y + 5.0 || isMenuOpen) return true;

	return false;
}

void MainWindow::DetectInput()
{
	// ignore key presses while a modal dialog window is open
	if (windowSystem.IsBlocked(mainWindow)) return;

	ImGuiIO& io = ImGui::GetIO();
	for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; key++)
	{
		const ImGuiKey pressedKey = static_cast<ImGuiKey>(key);
		InputState input;
		input.key = pressedKey;
		input.ctrl = io.KeyCtrl;
		input.shift = io.KeyShift;
		input.alt = io.KeyAlt;

		input.keyDown = ImGui::IsKeyPressed(pressedKey);
		input.keyHold = ImGui::IsKeyDown(pressedKey);
		input.keyUp = ImGui::IsKeyReleased(pressedKey);

		if (input.keyDown || input.keyHold || input.keyUp)
			midiApp->RegisterInput(input);
	}

	// Mouse buttons
	for (int button = 0; button < ImGuiMouseButton_COUNT; ++button)
	{
		InputState input;
		input.mouseButton = button;

		input.mouseDown = ImGui::IsMouseClicked(button);
		input.mouseHold = ImGui::IsMouseDown(button);
		input.mouseUp = ImGui::IsMouseReleased(button);

		if (input.mouseDown || input.mouseHold || input.mouseUp)
			midiApp->RegisterInput(input);
	}
}

void MainWindow::ToggleFullscreen()
{
	mainWindow->ToggleFullscreen();
}

void MainWindow::RenderUI()
{
	if (CanShowNavigationBar()) menuBuilder.Draw();
}

void MainWindow::InitializeTheme()
{
	Fonts::LoadFonts();
	// CometDefaultThemes::DefaultLightMode->ApplyTheme();
}

#undef STB_IMAGE_IMPLEMENTATION