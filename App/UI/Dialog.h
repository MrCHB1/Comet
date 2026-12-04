#pragma once

#include "imgui.h"
#include "App/WindowSystem.h"
#include "App/Localization/Localization.h"
#include <string>

// A dialog is now "content + a recipe for the native window it lives in".
// No registry: whoever owns the dialog (MainWindow) holds it as a plain member.
class Dialog
{
public:
	Dialog(const std::string& dlgId, Localization* localization)
		: dlgId(dlgId), localization(localization) {}
	virtual ~Dialog()
	{
		if (window)
		{
			window->SetOnClosed(nullptr); // the Window outlives us; don't let it call back into a dead Dialog
			window->Close();
		}
	}

	virtual const char* GetTitleTranslationKey() = 0;
	virtual void DrawContent() = 0;
	virtual ImVec2 GetInitialSize() { return ImVec2(0, 0); } // (0,0) = fit to content (old AlwaysAutoResize)
	virtual bool IsModal() { return true; }
	virtual void OnOpen() {}
	virtual void OnRegister() {}

	// called once by the owner after construction (replaces DialogManager::RegisterDialog)
	void Attach(WindowSystem* ws, Window* parent)
	{
		system = ws;
		ownerWindow = parent;
		OnRegister();
	}

	void Open()
	{
		std::string translatedTitle = TRANSLATE(GetTitleTranslationKey());
		
		if (window)
		{
			window->SetTitle(translatedTitle);
			window->Focus();
			return;
		}

		const ImVec2 size = GetInitialSize();
		WindowState s;
		s.title = translatedTitle;
		s.modal = IsModal();
		s.fitToContent = size.x <= 0.f || size.y <= 0.f;
		s.resizable = !s.fitToContent;
		s.width = s.fitToContent ? 420 : (int)size.x;
		s.height = s.fitToContent ? 160 : (int)size.y;

		window = system->OpenWindow(std::move(s), ownerWindow);
		if (!window) return;

		window->SetContent([this]() { DrawContent(); });
		window->SetOnClosed([this]() { window = nullptr; });
		OnOpen();
	}

	// safe to call from inside DrawContent: the window is destroyed at the end of the frame
	void Close()
	{
		if (window) window->Close();
	}

	bool IsOpened() const { return window != nullptr; }
	const std::string& GetID() const { return dlgId; }

protected:
	WindowSystem* system = nullptr;
	Window* ownerWindow = nullptr;
	Window* window = nullptr;
	const std::string dlgId;
	Localization* localization = nullptr;
};