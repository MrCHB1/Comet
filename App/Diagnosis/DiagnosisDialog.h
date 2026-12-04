#pragma once
#include "../UI/Dialog.h"
#include "../../MIDI/Diagnosis/Diagnoses.h"
#include "../../MIDI/Diagnosis/BlackMIDIDiagnosis.h"
#include "DiagnosisPanel.h"
#include <fstream>
#include "../../IntervalThread.h"

class MIDIApp;

class DiagnosisDialog : public Dialog
{
public:
	DiagnosisDialog(MIDIApp* app);
	~DiagnosisDialog()
	{
		Stop();
	}

	const char* GetTitleTranslationKey() override
	{
		return "dialog.diagnose.title";
	}

	void DrawContent() override;
	void Start(const std::string& path);
private:
	void SetRunning(bool running)
	{
		isRunning = running;
		if (running) isDiagnosing = true;
	}
	void Stop()
	{
		if (diagnoses) diagnoses->Stop();
		if (worker.joinable()) worker.join();
	}

	bool t_blackMidiDiagnosis = false;
	bool isRunning = false;
	bool isDiagnosing = false;
	std::shared_ptr<Diagnoses> diagnoses;
	MIDIApp* app;
	DiagnosisPanel* diagnosisInfoPanel = nullptr;
	std::ifstream currDiagnosisFile;

	std::unique_ptr<IntervalThread> timer;
	std::thread worker;
};