#include "MIDIApp.h"
#include "MainWindow.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <iostream>
#include <algorithm>
#include "../MIDI/AbstractMIDILoader.h"
#include "Render/NoteCounter/AbstractOverlayRenderer.h"
#include <thread>
#include <memory>
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "FFmpeg/FFmpegCommandBuilder.h"
#include "Utils.h"
#include "../Render/MIDIRendererPFA.h"
#include "../Render/MIDIRendererSynthesia.h"
#include "../Render/MIDIRendererEnhanced.h"
#include "../Render/MIDIRendererChannels.h"
#include "../Render/MIDIRendererMIDITrail.h"
#include "../Render/MIDIRendererVelocities.h"
#include "../Render/MIDIRendererCounter.h"
#include "../Render/MIDIRenderer.h" // Textured renderer + AbstractMIDIRenderer full definition
#include "Render/Renderer/KeyNoteIndexData.h"

#include "../ResourcePack/DefaultResourcePack.h"
#include "../ResourcePack/ResourcePackList.h"
#include "ColorPalette/ColorPaletteList.h"
#include "MIDI/MIDILoader.h"
#include "MIDI/MultithreadedMIDILoader.h"
#include "../MIDI/Timer/MIDITimer.h"
#include "App/UI/NavigationBar.h"
#include "../Render/RenderView.h"
#include "Render/NoteCounter/NoteCounterRenderer.h"
#include "Render/NoteCounter/StatsOverlayRenderer.h"
#include "Render/NoteCounter/NoteCounterInfo.h"
#include "Render/BlurredQuadRenderer.h"
#include "FFmpeg/FFmpegPipe.h"
#include "MIDI/Audio/MIDIAudio.h"
#include "MIDI/Audio/PrerenderEngine/PrerenderedEngine.h"
#include "Models.h"
#include "UI/Themes/Themes.h"
#include "FontList.h"
#include "Localization/Localization.h"
#include "App/Fonts.h"
#include "IntroWatermark.h"
#include "stb_image.h"

#include "Debug/Logger.h"

namespace
{
	// REFACTOR: one caller per translation unit; Debug/Logger.h stays out of pch.h by design.
	static inline Logger::LogCaller logger = Logger::GetCaller("MIDIApp");
}

MIDIApp::MIDIApp(MainWindow* mainWindow)
{
	// REFACTOR: per-step Debug logging for startup. NOTE: `this->mainWindow` is only assigned at the
	// end of the constructor, so nothing here may dereference it.
	config = MIDIPlayerConfig{};
	logger.Debug("MIDIApp init: loading config");
	config.LoadConfigOrDefault();

	localization = std::make_unique<Localization>();
	logger.Debug("MIDIApp init: preloading languages");
	localization->PreloadLanguages();
	SetLanguage(config.app.language);

	logger.Debug("MIDIApp init: creating render view, timer and navigation bar");
	renderView = std::make_shared<RenderView>();
	timer = std::make_shared<MIDITimer>();
	navigationBar = std::make_unique<NavigationBar>(this, renderView.get());

	noteCounterInfo = std::make_shared<NoteCounterInfo>();
	// initialize overlays
	overlays.emplace_back(std::make_unique<NoteCounterRenderer>(noteCounterInfo, this));
	overlays.emplace_back(std::make_unique<StatsOverlayRenderer>(this));
	logger.Debug("MIDIApp init: loading models");
	Models::LoadModels();

	this->mainWindow = mainWindow;
	logger.Info("MIDIApp initialized");
}

MIDIApp::~MIDIApp()
{
	if (midiAudio)
	{
		config.audioSettings = midiAudio->GetSettings();
		timer->Pause();
		midiAudio->Reset();
	}
	if (renderer)
	{
		config.renderersSettings[renderer->GetSerializationKey()] = renderer->GetSettings();
	}
	config.SaveConfig();
	Models::UnloadModels();
}

void MIDIApp::SetLanguage(const std::string& id)
{
	std::string lang = id;
	// REFACTOR: the silent en-US fallback made a missing language impossible to diagnose.
	if (!localization->LanguageExists(id))
	{
		logger.Warn("Language \"{}\" is unavailable - falling back to en-US", id);
		lang = "en-US";
	}

	config.app.language = lang;
	localization->LoadLanguage(lang);
	localizationDirty = true;
}

bool MIDIApp::IsGLReady() const
{
	if (!mainWindow) return false;
	return mainWindow->IsGLReady();
}

std::unique_ptr<AbstractMIDILoader> MIDIApp::CreateLoader(const char* path)
{
	std::unique_ptr<AbstractMIDILoader> loader;
	if (config.midi.multithreadedLoading)
		loader = std::make_unique<MultithreadedMIDILoader>(path);
	else
		loader = std::make_unique<MIDILoader>(path);

	loader->SetLoadOnlyNotes(config.midi.loadNotesOnly);
	return std::move(loader);
}

void MIDIApp::LoadMIDI(const char* path)
{
	std::lock_guard<std::mutex> lock(appMutex);

	if (loading) return;
	UnloadMIDI();
	loading.store(true);
	std::unique_ptr<AbstractMIDILoader> loader = CreateLoader(path);
	prog = loader.get();

	std::thread([this, loader = std::move(loader), pathStr = std::string(path)]() {
		std::unique_ptr<MIDISequence> seq;
		try
		{
			auto* config = this->GetConfig();
			long startMs = static_cast<long>(Utils::GetCurrTime<std::chrono::milliseconds>());
			seq = loader->Load(config->midi.timeBasedLoading);
			long endMs = static_cast<long>(Utils::GetCurrTime<std::chrono::milliseconds>());

			logger.Info("Loaded {} in {} ms", pathStr, endMs - startMs);
		}
		catch (const std::runtime_error& e)
		{
			// REFACTOR: was a raw stdout print; loading failures are errors and belong on stderr.
			logger.Error("Failed to load {}: {}", pathStr, e.what());

			if (this->prog == loader.get())
				this->prog = nullptr;

			this->loading.store(false);
			return;
		}

		bool hasStopped = this->prog->hasStopped.load();

		if (this->prog == loader.get())
			this->prog = nullptr;

		if (!hasStopped && seq)
		{
			this->pendingTitle = std::filesystem::path(pathStr).filename().string();
			seq->SetSequenceID(MIDISequence::NextSequenceID()); // will be used for rebuilding key index data

			loader->SetName("Building note index...");
			// Phase only - the per-key loop below stays silent for performance.
			logger.Debug("MIDI phase: building the note index");
			auto data = std::make_unique<KeyNoteIndexData>();
			data->sourceSequenceID = seq->GetSequenceID();

			std::atomic<size_t> next{ 0 };
			auto worker = [&] {
				for (size_t k; (k = next.fetch_add(1)) < MIDI_KEYS;)
				{
					const NoteSequence& n = seq->mergedNotes[k];
					data->keyNoteIndices[k].Build(n.tick.data(), n.gate.data(), n.Size());
				}
				};
			std::vector<std::future<void>> fs;
			for (size_t w = 1; w < data->threadPool.WorkerCount(); ++w)
				fs.push_back(data->threadPool.SubmitJobWithFuture(worker));
			worker();
			for (auto& f : fs) f.get();
			this->pendingKeyIndex = std::move(data);

			this->pendingSeq = std::move(seq);
			this->hasPendingSeq.store(true);
			logger.Info("MIDI ready for playback: {}", this->pendingTitle);
		}

		this->loading.store(false);
		}).detach();
	return;
}

void MIDIApp::UnloadMIDI()
{
	if (!hasSequence) return;
	timer->Pause();
	midiAudio->Reset();
	renderer->UnloadSequence();
	pendingSeq.reset();
	hasSequence = false;
	mainWindow->SetTitleInfo();
}

void MIDIApp::UpdatePendingSequence()
{
	if (!hasPendingSeq.exchange(false)) return;

	MIDISequence* seq = pendingSeq.get();
	if (pendingKeyIndex) renderer->SetKeyIndexData(std::move(pendingKeyIndex));
	renderer->LoadSequence(seq);
	navigationBar->SetMIDILengthFromSeq(*seq);
	noteCounterInfo->ppq.value = seq->resolution;
	hasSequence = true;
	seqLength = seq->CalcLengthMilliseconds() / 1000.0;

	midiAudio->Start(seq, this->timer);
	timer->ClearFlags();
	timer->Start(-3.0);
	mainWindow->SetTitleInfo(pendingTitle);

	// kick off the "Now playing" card
	previewIntroStart = Utils::GetCurrTime<std::chrono::microseconds>() / 1000000.0;
}

void MIDIApp::DrawIntroWatermark()
{
	introBlurH = 0.f;
	if (!hasSequence) return;
	// skip if no watermark
	if (rendering && !currentRenderSettings.showWatermark) return;

	Localization* localization = GetLocalization();

	const ImGuiIO& io = ImGui::GetIO();
	const int w = (int)io.DisplaySize.x;
	const int h = (int)io.DisplaySize.y;

	std::string watermarkLabel = std::vformat(
		TRANSLATE(rendering ? "watermark.rendered" : "watermark.playing"),
		std::make_format_args(COMET_VERSION));

	IntroWatermark::Band band;
	if (rendering)
	{
		float t = (float)std::max(currentFrame, 0) / (float)currentRenderSettings.fps;
		band = IntroWatermark::Draw(pendingTitle, t, watermarkLabel, w, h,
			(ImTextureID)(uintptr_t)introLogoTex);
	}
	else if (previewIntroStart >= 0.0)
	{
		double now = Utils::GetCurrTime<std::chrono::microseconds>() / 1000000.0;
		float t = (float)(now - previewIntroStart);
		if (t > IntroWatermark::Duration)
		{
			previewIntroStart = -1.0;
			return;
		}
		band = IntroWatermark::Draw(pendingTitle, t, watermarkLabel, w, h,
			(ImTextureID)(uintptr_t)introLogoTex);
	}

	if (band.active && h > 0)
	{
		introBlurY = 1.0f - band.y1 / (float)h;
		introBlurH = (band.y1 - band.y0) / (float)h;
	}
}

template <typename T>
void MIDIApp::SetRenderer()
{
	GLFWwindow* mainHandle = mainWindow ? mainWindow->GetInternalWindow() : nullptr;
	if (mainHandle && glfwGetCurrentContext() == mainHandle)
		ApplyRenderer<T>();                                    // startup, menu items, shortcuts
	else
		pendingRenderer = [this]() { ApplyRenderer<T>(); };    // called from a dialog's context
}

template <typename T>
void MIDIApp::ApplyRenderer()
{
	static_assert(std::is_base_of_v<AbstractMIDIRenderer, T>, "T must derive from AbstractMIDIRenderer");

	int width = config.render.GetWidth();
	int height = config.render.GetHeight();
	// hacky but oh well
	for (auto& overlay : overlays)
	{
		overlay->OnResize(width, height);
	}

	// save current renderer settings before destroying it
	if (this->renderer)
	{
		std::string oldKey = this->renderer->GetSerializationKey();
		config.renderersSettings[oldKey] = this->renderer->GetSettings();
	}

	// get renderer's sequence so the new one can automatically load it
	MIDISequence* seq = nullptr;
	if (this->renderer) seq = this->renderer->GetSequence();

	// and finally, get old key indices
	std::unique_ptr<KeyNoteIndexData> keyIndexData =
		this->renderer ? this->renderer->TakeKeyIndexData() : nullptr;

	this->renderer = std::make_unique<T>(this);
	this->renderer->OnResize(width, height);
	this->renderer->SetNoteCounter(noteCounterInfo);
	this->renderer->Initialize();

	// load new renderer settings IF they exist in config storage
	std::string newKey = this->renderer->GetSerializationKey();
	if (config.renderersSettings[newKey])
	{
		this->renderer->LoadSettings(config.renderersSettings[newKey]);
	}

	if (seq != nullptr)
	{
		if (keyIndexData) this->renderer->SetKeyIndexData(std::move(keyIndexData));
		this->renderer->LoadSequence(seq);
	}

	if (blurredQuadRenderer)
		blurredQuadRenderer->SetSceneTexture(this->renderer->GetSceneTexture());

	// ensure the colors are properly loaded if using images for colors
	auto* colorList = GetColorList();
	ColorAsset& colorAsset = this->renderer->GetColorAsset();
	if (config.render.GetUseColorsFromImage())
	{
		colorList->SetPalette(config.render.paletteID);
		auto& palette = colorList->GetCurrentPalette();
		colorAsset.LoadColors(palette.palette, config.render.loopColors);
	}

	// shuffle colors!
	if (config.render.shuffleColors) colorAsset.ShuffleColors(config.render.shuffleSeed);
	else colorAsset.RestoreColors();
}

void MIDIApp::ApplyPendingRenderer()
{
	if (!pendingRenderer) return;
	auto fn = std::move(pendingRenderer);
	pendingRenderer = nullptr;
	fn();
}

#define TEMPLATE_FOR_RENDERERS(name) \
	template void name<MIDIRendererPFA>(); \
	template void name<MIDIRendererSynthesia>(); \
	template void name<MIDIRenderer>(); \
	template void name<MIDIRendererEnhanced>(); \
	template void name<MIDIRendererMIDITrail>(); \
	template void name<MIDIRendererChannels>(); \
	template void name<MIDIRendererVelocities>(); \
	template void name<MIDIRendererCounter>()

TEMPLATE_FOR_RENDERERS(MIDIApp::SetRenderer);
TEMPLATE_FOR_RENDERERS(MIDIApp::ApplyRenderer);

#undef TEMPLATE_FOR_RENDERERS

// called after glfw/glad initialization has finished, and is safe to load stuff, such as images, for rendering
void MIDIApp::LoadResources()
{
	themesList = std::make_unique<ThemesList>("./assets/themes");
	themesList->SetThemeAndApply(config.app.currThemeID);

	auto defaultPack = DefaultResourcePack::Instance();
	defaultPack->Init();

	// load color palettes
	LoadColorPalettes();

	// load resource packs
	packList = std::make_unique<ResourcePackList>();
	packList->RefreshList();

	int width = config.render.GetWidth();
	int height = config.render.GetHeight();

#ifdef COMET_DEBUG
	std::cout << std::endl << "[MIDIApp] Initializing render engine...\n" << std::endl;
#endif
	RendererType currRenderer = config.render.GetCurrentRenderer();

	switch (currRenderer)
	{
	case RendererType::PFA:
		SetRenderer<MIDIRendererPFA>();
		break;
	case RendererType::Synthesia:
		SetRenderer<MIDIRendererSynthesia>();
		break;
	case RendererType::Textured:
		SetRenderer<MIDIRenderer>();
		break;
	case RendererType::Enhanced:
		SetRenderer<MIDIRendererEnhanced>();
		break;
	case RendererType::MIDITrail:
		SetRenderer<MIDIRendererMIDITrail>();
		break;
	case RendererType::Channels:
		SetRenderer<MIDIRendererChannels>();
		break;
	case RendererType::Velocities:
		SetRenderer<MIDIRendererVelocities>();
		break;
	case RendererType::CounterOnly:
		SetRenderer<MIDIRendererCounter>();
		break;
	default:
		SetRenderer<MIDIRendererPFA>();
		break;
	}

	blurredQuadRenderer = std::make_unique<BlurredQuadRenderer>();
	blurredQuadRenderer->SetSceneTexture(renderer->GetSceneTexture());

	renderFramebuffer = std::make_unique<Framebuffer>();
	renderFramebuffer->Setup(width, height);
	fullscreenQuad = std::make_unique<Quad>();
	fullscreenQuad->SetShader(SCENE_SHADER);
	fullscreenQuad->SetTransform({ glm::vec3(0.0f), glm::vec2(1.0f) }, false);
#ifdef COMET_DEBUG
	std::cout << std::endl << "[MIDIApp] Render engine initialized\n" << std::endl;
#endif

	// load audio stuff
	midiAudio = std::make_unique<MIDIAudio>();
	midiAudio->LoadSettings(config.audioSettings);
	midiAudio->GetCurrentEngine()->Initialize();

	LoadIntroLogo();
}

void MIDIApp::LoadIntroLogo()
{
	int w = 0, h = 0, channels = 0;
	unsigned char* px = stbi_load("./assets/icons/icon512.png", &w, &h, &channels, 4);
	if (!px)
	{
		// REFACTOR: non-fatal resource miss, so Warn rather than Error; routed through the logger.
		logger.Warn("Failed to load the intro logo (assets/icons/icon512.png) - skipping the intro image");
		return;
	}

	GLuint tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	glGenerateMipmap(GL_TEXTURE_2D);
	stbi_image_free(px);

	introLogoTex = tex;
}

void MIDIApp::BuildFontAtlas()
{
	fontList = std::make_unique<FontList>();
	auto& io = ImGui::GetIO();

	// 1. default UI font (18px so it matches the CJK font), then CJK fallback
	ImFontConfig defCfg;
	defCfg.SizePixels = 18.0f;
	io.Fonts->AddFontDefault(&defCfg);
	Fonts::MergeI18nFonts(18.0f);

	// 2. each user-selectable font, each followed by its own CJK fallback
	fontList->RegisterFontsIntoAtlas(io.Fonts, 18.0f);
}
void MIDIApp::LoadColorPalettes()
{
	if (colorList == nullptr)
		colorList = std::make_shared<ColorPaletteList>();
}

MIDISequence* MIDIApp::GetRendererSequence()
{
	AbstractMIDIRenderer* renderer = GetRenderer();
	if (!renderer) return nullptr;
	return renderer->GetSequence();
}

void MIDIApp::Update()
{
	UpdatePendingSequence();

	ImVec4 bgColor = config.render.GetBackground();
	renderFramebuffer->Bind();

	int width = renderFramebuffer->GetWidth();
	int height = renderFramebuffer->GetHeight();

	glViewport(0, 0, width, height);

	float bgAlpha = (rendering && currentRenderSettings.renderTransparencyMask) ? 0.0f : 1.0f;
	glClearColor(bgColor.x, bgColor.y, bgColor.z, bgAlpha);
	glClear(GL_COLOR_BUFFER_BIT);

	if (rendering)
	{
		renderer->Render(1.0 / (double)currentRenderSettings.fps);
	}
	else
	{
		double time = Utils::GetCurrTime<std::chrono::microseconds>() / 1000000.0;
		renderer->Render(time - lastFrameTime);
		UpdateNoteCounterInfo();
		lastFrameTime = time;
	}

	// make sure the render framebuffer is bound
	renderFramebuffer->Bind();
	{
		{
			ShaderBind blurBind(*BLUR_SHADER);
			BLUR_SHADER->SetFloat("width", width);
			BLUR_SHADER->SetFloat("height", height);
			BLUR_SHADER->SetInt("scene", 0);
		}

		{
			ShaderBind sceneBind(*SCENE_SHADER);
			SCENE_SHADER->SetInt("scene", 0);
		}

		TextureBind sceneTextureBind(renderer->GetSceneTexture(), 0);
		fullscreenQuad->Draw();
	}

	for (auto& overlay : overlays)
	{
		if (!overlay->IsShown()) continue;

		glm::vec2 counterResolution = overlay->GetOverlaySize();
		float heightOffset = rendering || !mainWindow->CanShowNavigationBar() ? 0.0 : navigationBar->GetPosition().y + navigationBar->GetResolution().y;
		glm::vec2 counterPos = overlay->GetOverlayPosition();

		if (config.overlayInfo.blurBehind)
			blurredQuadRenderer->Render({ glm::vec3(counterPos.x, counterPos.y, 0.0f), glm::vec2(counterResolution.x, counterResolution.y) });

		overlay->Render(heightOffset);
	}

	// frosted band behind the intro card (ImGui draws the card itself on top later)
	if (introBlurH > 0.f)
		blurredQuadRenderer->Render({ glm::vec3(0.0f, introBlurY, 0.0f), glm::vec2(1.0f, introBlurH) });

	renderFramebuffer->Unbind();

	// render what was in the framebuffer
	{
		int winW, winH;
		GLFWwindow* window = mainWindow->GetInternalWindow();
		glfwGetFramebufferSize(window, &winW, &winH);
		glViewport(0, 0, winW, winH);

		{
			ShaderBind sceneBind(*SCENE_SHADER);
			SCENE_SHADER->SetInt("scene", 0);
		}

		TextureBind sceneTextureBind(renderFramebuffer->GetSceneTexture(), 0);
		fullscreenQuad->Draw();
	}

	if (!rendering)
	{
		if (mainWindow->CanShowNavigationBar())
		{
			// frosted glass effect thingy
			auto size = navigationBar->GetResolution();
			auto pos = navigationBar->GetPosition();

			blurredQuadRenderer->Render({
				glm::vec3(
					pos.x / width,
					1.0f - (pos.y + size.y) / height,
					0.0f
				),
				glm::vec2(
					size.x / width,
					size.y / height
				)
				});

			navigationBar->Draw();
		}

		if (hasSequence && timer->Elapsed() >= seqLength + 3.0 && !timer->IsPaused())
		{
			timer->Pause();
		}
	}
}

void MIDIApp::UpdateNoteCounterInfo()
{
	double time = Utils::GetCurrTime<std::chrono::microseconds>() / 1000000.0;
	fps = 1.0 / (time - lastFrameTime);
	audioBuffer = -1.0;
	auto* prAudio = dynamic_cast<PrerenderedEngine*>(GetMIDIAudio()->GetCurrentEngine());
	if (prAudio)
	{
		audioBuffer = prAudio->GetBufferSeconds();
	}
}

void MIDIApp::RegisterInput(InputState& inputState)
{
	if (inputState.keyDown)
	{
		MIDIPlayerConfig* config = GetConfig();

		switch (inputState.key)
		{
		case ImGuiKey_Space:
		{
			if (IsRendering()) return;
			// TODO: ignore when no sequence is loaded
			timer->TogglePause();
			break;
		}
		case ImGuiKey_LeftArrow:
		{
			if (IsRendering()) return;
			double currTime = timer->Elapsed();
			double seekTime = std::max(-3.0, currTime - config->navigation.seekBackwardSeconds);
			timer->NavigateTo(seekTime);
			break;
		}
		case ImGuiKey_RightArrow:
		{
			if (IsRendering()) return;
			double currTime = timer->Elapsed();
			double seekTime = std::min(seqLength + 5.0, currTime + config->navigation.seekForwardSeconds);
			timer->NavigateTo(seekTime);
			break;
		}
		// seeks to previous tick
		case ImGuiKey_Comma: // <
		{
			if (IsRendering()) return;
			// VERY hacky, lmfao
			MIDISequence* seq = nullptr;
			if (this->renderer) seq = GetRenderer()->GetSequence();
			if (!seq) return;

			TempoMap* tempoMap = seq->GetTempoMap();
			if (!tempoMap) return;

			double currTime = timer->Elapsed();
			long currTick = tempoMap->SecsToTicksFromMap(seq->resolution, currTime);
			timer->NavigateTo(tempoMap->TicksToSecsFromMap(seq->resolution, currTick - 1));
			break;
		}
		case ImGuiKey_Period: // >
		{
			if (IsRendering()) return;

			MIDISequence* seq = nullptr;
			if (this->renderer) seq = GetRenderer()->GetSequence();
			if (!seq) return;

			TempoMap* tempoMap = seq->GetTempoMap();
			if (!tempoMap) return;

			double currTime = timer->Elapsed();
			long currTick = tempoMap->SecsToTicksFromMap(seq->resolution, currTime);
			timer->NavigateTo(tempoMap->TicksToSecsFromMap(seq->resolution, currTick + 1));
			break;
		}
		case ImGuiKey_Enter:
		{
			if (!inputState.alt) return;
			mainWindow->ToggleFullscreen();
			break;
		}
		default:
			break;
		}
	}

	GetRenderer()->OnInput(inputState);
}

void MIDIApp::OnResize(int width, int height)
{
	if (rendering) return;

	config.render.SetWidth(width);
	config.render.SetHeight(height);

	if (!renderer)
	{
		std::cout << "Renderer uninitialized!" << std::endl;
		return;
	}
	renderer->OnResize(width, height);
	for (auto& overlay : overlays)
	{
		overlay->OnResize(width, height);
	}
	renderFramebuffer->Resize(width, height);
}

void MIDIApp::RunFrame()
{
	DrawIntroWatermark();

	if (rendering)
	{
		if (ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			rendering.store(false);
		}

		double effectiveStart = currentRenderSettings.renderRange
			? currentRenderSettings.rangeStart
			: -currentRenderSettings.midiStartDelay;

		double midiTime = effectiveStart + (double)currentFrame / (double)currentRenderSettings.fps;
		this->timer->NavigateTo(midiTime);

		Update();

		double stopTime = currentRenderSettings.renderRange
			? std::min(seqLength + 5.0, currentRenderSettings.rangeEnd)
			: seqLength + 5.0;

		if (!this->rendering || midiTime >= stopTime)
		{
			std::cout << "Rendering complete or stopped!" << std::endl;
			ffmpegPipe->Close();
			this->FinalizeRendering();
			this->timer->NavigateTo(lastSavedTimeSecs);
			return;
		}
	}
	else
	{
		Update();
	}
}

void MIDIApp::CaptureFrame()
{
	if (!this->rendering) return;

	int width = renderFramebuffer->GetWidth(),
		height = renderFramebuffer->GetHeight();

	renderFramebuffer->Bind();
	glViewport(0, 0, width, height);
	if (currentFrame >= 0)
	{
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

		glReadPixels(0, 0, width, height,
			GL_RGBA, GL_UNSIGNED_BYTE, exportPixels.data());
		ffmpegPipe->Write(exportPixels.data(), exportPixels.size());
	}
	renderFramebuffer->Unbind();

	// draw back onto the screen
	{
		int winW, winH;
		GLFWwindow* window = mainWindow->GetInternalWindow();
		glfwGetFramebufferSize(window, &winW, &winH);
		glViewport(0, 0, winW, winH);

		ShaderBind sceneBind(*SCENE_SHADER);
		SCENE_SHADER->SetInt("scene", 0);
		TextureBind sceneTextureBind(renderFramebuffer->GetSceneTexture(), 0);
		fullscreenQuad->Draw();
	}

	currentFrame++;
	if (currentFrame % 10 == 0) std::cout << "Rendered frame " << currentFrame << std::endl;
}

// Will render to a video until cancelled
void MIDIApp::RenderMIDIVideo(const RenderSettings& renderSettings)
{
	this->lastSavedTimeSecs = this->timer->Elapsed();
	this->currentRenderSettings = renderSettings;

	this->PrepareRendering();
	this->currentFrame = -1; // -1 to account for renderers that might need an extra frame to fully settle

	this->exportPixels.resize(renderSettings.width * renderSettings.height * 4);

	// setup FFmpeg
	std::string cmd = FFmpegCommandBuilder::BuildFFmpegCommand(renderSettings);
	std::cout << "Running FFmpeg command: " << cmd << std::endl;
	ffmpegPipe = std::make_unique<FFmpegPipe>();
	if (!ffmpegPipe->Open(cmd))
	{
		std::cout << "Failed to open FFmpeg." << std::endl;
		this->FinalizeRendering();
		return;
	}
}

void MIDIApp::PrepareRendering()
{
	std::lock_guard<std::mutex> lock(renderMtx);
	this->rendering = true;

	int previewWidth = 0;
	int previewHeight = 0;
	GLFWwindow* window = mainWindow->GetInternalWindow();
	glfwGetWindowSize(window, &previewWidth, &previewHeight);

	renderer->OnResize(currentRenderSettings.width, currentRenderSettings.height);
	for (auto& overlay : overlays)
	{
		overlay->OnResize(currentRenderSettings.width, currentRenderSettings.height);
	}
	renderFramebuffer->Resize(currentRenderSettings.width, currentRenderSettings.height);

	lastRenderStartTimeMs = (double)(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
	if (!timer->IsPaused()) timer->Pause();
	midiAudio->Mute();
	GetRenderer()->ResetRenderer();
}

void MIDIApp::FinalizeRendering()
{
	std::lock_guard<std::mutex> lock(renderMtx);
	this->rendering = false;

	int winW, winH;
	GLFWwindow* window = mainWindow->GetInternalWindow();
	glfwGetFramebufferSize(window, &winW, &winH);
	config.render.SetWidth(winW);
	config.render.SetHeight(winH);

	renderer->OnResize(winW, winH);
	for (auto& overlay : overlays)
	{
		overlay->OnResize(winW, winH);
	}
	renderFramebuffer->Resize(winW, winH);

	double endRenderTime = (double)(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
	std::cout << "Rendered MIDI in " << Utils::FormatDuration2(endRenderTime - lastRenderStartTimeMs) << "!" << std::endl;

	midiAudio->Unmute();
	GetRenderer()->ResetRenderer();
}