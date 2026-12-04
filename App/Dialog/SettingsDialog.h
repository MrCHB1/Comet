#pragma once

#include "App/UI/Dialog.h"

class MIDIApp;

class SettingsDialog : public Dialog
{
public:
	SettingsDialog(MIDIApp* app);
	const char* GetTitleTranslationKey() override { return "dialog.settings.title"; }
	void DrawContent() override;
	ImVec2 GetInitialSize() override { return ImVec2(760.0f, 650.0f); }
	// ImGuiWindowFlags GetWindowFlags() override { return ImGuiWindowFlags_NoSavedSettings; }
private:
	MIDIApp* app;

	void DrawAppTab();
	void DrawVisualTab();
	void DrawAudioTab();
	void DrawMIDITab();
};