#include "DiagnosisDialog.h"
#include "../../MIDI/Diagnosis/BasicDiagnosis.h"
#include "../../Utils.h"
#include <thread>
#include <nfd.h>
#include <filesystem>

#include "App/MIDIApp.h"
#include "App/Localization/Localization.h"

DiagnosisDialog::DiagnosisDialog(MIDIApp* app)
	: Dialog("diagnosis", app->GetLocalization()), app(app)
{
	diagnosisInfoPanel = new DiagnosisPanel(app);
}

void DiagnosisDialog::DrawContent()
{
	ImGui::BeginChild("##diagnosisContent", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY);
	if (isDiagnosing && diagnoses)
	{
		diagnosisInfoPanel->Update();
		diagnosisInfoPanel->Draw();
		ImGui::Separator();
		if (diagnoses && diagnoses->IsRunning())
		{
			if (ImGui::Button(TRANSLATE("menu.play.stop").c_str()))
			{
				diagnoses->Stop();
				diagnosisInfoPanel->SetStatus(
					TRANSLATE("dialog.diagnose.status.stopped"));
			}
		}
		else
		{
			if (ImGui::Button(TRANSLATE("dialog.diagnose.another").c_str()))
			{
				isDiagnosing = false;
			}
			ImGui::SameLine();
			if (ImGui::Button(TRANSLATE("dialog.diagnose.copy").c_str()))
			{
				std::string toCopy = diagnoses->CreateSummaryText();
				ImGui::SetClipboardText(toCopy.c_str());
			}
		}
	}
	else
	{
		ImGui::Text(TRANSLATE("dialog.diagnose.alsorun").c_str());
		ImGui::Checkbox(TRANSLATE("dialog.diagnose.bmdiag").c_str(), &t_blackMidiDiagnosis);
		if (ImGui::Button(TRANSLATE("dialog.diagnose.clickhere").c_str(), ImVec2(350, 500)))
		{
			std::string path;
			Utils::ChooseFile(path);
			if (!path.empty())
				Start(path);
		}

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("DIAGNOSE_MIDI"))
			{
				const char* dropped = static_cast<const char*>(payload->Data);
				Start(std::string(dropped, strnlen(dropped, (size_t)payload->DataSize)));
			}

			ImGui::EndDragDropTarget();
		}
	}
	ImGui::EndChild();
	ImGui::Separator();
	if (ImGui::Button(TRANSLATE("dialog.close").c_str()))
	{
		Stop();
		Close();
	}
}

void DiagnosisDialog::Start(const std::string& path)
{
	Stop();

	auto filePath = std::filesystem::path(path);

	std::vector<std::unique_ptr<ADiagnosis>> list;
	list.push_back(std::make_unique<BasicDiagnosis>(app, path.c_str()));
	if (t_blackMidiDiagnosis)
		list.push_back(std::make_unique<BlackMIDIDiagnosis>(app, path.c_str()));

	diagnoses = std::make_shared<Diagnoses>(std::move(list));
	isDiagnosing = true;
	diagnosisInfoPanel->SetTitle(filePath.filename().string());
	diagnosisInfoPanel->SetDiagnoses(diagnoses);

	auto diag = diagnoses;
	worker = std::thread([diag]() { diag->RunAll(); });
}