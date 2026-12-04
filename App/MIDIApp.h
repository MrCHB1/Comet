#pragma once

#include "../Config/MIDIPlayerConfig.h"
#include "VideoRender/RenderSettings.h"

#include <memory>
#include <mutex>
#include <atomic>
#include <vector>
#include <cstdint>
#include <type_traits>

class MainWindow;
class ThemesList;
class FontList;
class AbstractMIDIRenderer;
class AbstractOverlayRenderer;
class NavigationBar;
class NoteCounterInfo;
class NoteCounterRenderer;
class BlurredQuadRenderer;
class ResourcePackList;
class ColorPaletteList;
class RenderView;
class Progress;
class MIDITimer;
class MIDIAudio;
class Framebuffer;
class Quad;
class FFmpegPipe;
class AbstractMIDILoader;
class MIDISequence;
class Localization;

// Matches Dear ImGui's `enum ImGuiKey : int { ... };` declaration exactly
// (name, underlying type, non-class enum) so we can use it here without
// pulling in the rest of imgui.h.
enum ImGuiKey : int;

struct InputState;
struct KeyNoteIndexData;

class MIDIApp
{
public:
	MIDIApp(MainWindow* mainWindow);
	~MIDIApp();

	AbstractMIDIRenderer* GetRenderer()
	{
		return renderer.get(); // unique_ptr<T>::get() is fine with incomplete T
	}

	template <typename T>
	void SetRenderer();

	template <typename T>
	void ApplyRenderer();

	void ApplyPendingRenderer();
	std::function<void()> pendingRenderer;

	bool IsGLReady() const;
	void LoadResources();
	void LoadColorPalettes();
	void LoadMIDI(const char* path);
	void UnloadMIDI();
	void UpdatePendingSequence();
	void RenderMIDIVideo(const RenderSettings& renderSettings);
	void RegisterInput(InputState& inputState);

	Localization* GetLocalization() { return localization.get(); }
	void SetLanguage(const std::string& id);
	[[nodiscard]] const bool WasLocalizationDirty()
	{
		return std::exchange(localizationDirty, false);
	}

	MIDISequence* GetRendererSequence();
	MIDIAudio* GetMIDIAudio() { return midiAudio.get(); }
	ThemesList* GetThemeList() { return themesList.get(); }
	FontList* GetFontList() { return fontList.get(); }
	NoteCounterInfo* GetNoteCounterInfo() { return noteCounterInfo.get(); }
	MIDIPlayerConfig* GetConfig() { return &config; }
	RenderView* GetRenderView() { return renderView.get(); }
	std::shared_ptr<MIDITimer> GetTimer() { return timer; }
	Progress* GetProgress() { return prog; }
	ResourcePackList* GetPackList() { return packList.get(); }
	ColorPaletteList* GetColorList() { return colorList.get(); }
	NavigationBar* GetNavigationBar() { return navigationBar.get(); }
	std::string GetLastLoadedMIDIName() const { return pendingTitle; }

	const RenderSettings& GetCurrentRenderSettings() const { return currentRenderSettings; }

	const double GetFPS() const
	{
		return fps;
	}
	const double GetAudioBufferSeconds() const
	{
		return audioBuffer;
	}

	bool IsLoading() const { return loading.load(); }
	bool IsRendering() const { return rendering.load(); }

	void BuildFontAtlas();

	void Update();
	void UpdateNoteCounterInfo();
	void RunFrame();
	void CaptureFrame();
	void OnResize(int width, int height);

	// Body lives in MIDIApp.cpp: constructs MIDILoader/MultithreadedMIDILoader
	// via make_shared, which needs their complete types.
	std::unique_ptr<AbstractMIDILoader> CreateLoader(const char* path);

	bool hasSequence = false;
	std::atomic_bool rendering = false;
	double seqLength = 0.0;
private:
	MainWindow* mainWindow;
	MIDIPlayerConfig config;

	std::unique_ptr<Localization> localization;
	bool localizationDirty = false;

	std::unique_ptr<ThemesList> themesList;
	std::unique_ptr<FontList> fontList;
	std::unique_ptr<AbstractMIDIRenderer> renderer;
	std::vector<std::unique_ptr<AbstractOverlayRenderer>> overlays;
	std::unique_ptr<NavigationBar> navigationBar;
	std::shared_ptr<NoteCounterInfo> noteCounterInfo;
	// std::unique_ptr<NoteCounterRenderer> noteCounterRenderer;
	std::unique_ptr<BlurredQuadRenderer> blurredQuadRenderer; // for everything including note counter background, etc.
	std::unique_ptr<ResourcePackList> packList;
	std::shared_ptr<ColorPaletteList> colorList;
	std::shared_ptr<RenderView> renderView;
	Progress* prog = nullptr;
	std::shared_ptr<MIDITimer> timer;
	std::unique_ptr<MIDIAudio> midiAudio;
	std::atomic_bool loading = false;

#pragma region Stats
	double fps = 0.0;
	double audioBuffer = -1.0;
#pragma endregion

#pragma region Framebuffer for rendering
	std::unique_ptr<Framebuffer> renderFramebuffer;
	std::unique_ptr<Quad> fullscreenQuad;
#pragma endregion

	std::mutex appMutex;
	std::mutex thisMtx;
	std::mutex renderMtx;

	double lastRenderStartTimeMs = 0;
	double lastSavedTimeSecs = 0;
	double lastFrameTime = 0;
	RenderSettings currentRenderSettings;
	int currentFrame = 0;
	std::vector<uint8_t> exportPixels{};
	std::unique_ptr<FFmpegPipe> ffmpegPipe;

	// staging variables for thread-safe loading
	std::unique_ptr<MIDISequence> pendingSeq;
	std::unique_ptr<KeyNoteIndexData> pendingKeyIndex;
	std::string pendingTitle = "";
	std::atomic_bool hasPendingSeq{ false };

	// animated "Rendered with Comet" / "Now playing" card
	unsigned int introLogoTex = 0; // GL texture of assets/icons/icon512.png
	void LoadIntroLogo();
	void DrawIntroWatermark();
	double previewIntroStart = -1.0; // wall-clock secs when the current MIDI finished loading; <0 = not showing
	float introBlurY = 0.f;          // normalized, bottom-origin
	float introBlurH = 0.f;          // 0 = no blur this frame

	// prepares the app for rendering (disabling navigation, ui, etc.)
	void PrepareRendering();
	// finalizes rendering (re-enables navigation, etc.)
	void FinalizeRendering();
};