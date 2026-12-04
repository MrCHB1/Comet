#include "App/MIDIApp.h"
#include "DiagnosisPanel.h"
#include "imgui.h"
#include <chrono>
#include <iostream>

void DiagnosisPanel::SetDiagnoses(std::shared_ptr<Diagnoses> diagnoses)
{
	statusLocked = false;
	statusLabel.clear();

	this->diagnoses = diagnoses;
	lastRunningIdx = 0;
	started = -1L;
	progs.clear();
	fields.clear();
	topLevelViews.clear();

	int i, l;

	for (i = 0, l = diagnoses->GetDiagnosisCount(); i < l; i++)
	{
		ADiagnosis* d = diagnoses->GetDiagnosis(i);
		progs[d] = 0;
	}

	for (i = 0, l = diagnoses->GetDiagnosisCount(); i < l; i++)
	{
		ADiagnosis* d = diagnoses->GetDiagnosis(i);
		if (i != 0)
		{

		}
		for (auto& field : d->GetFields())
		{
			std::shared_ptr<DiagnosisFieldView> view = DiagnosisFieldView::CreateView(app, d, field);
			fields[field] = view;
			topLevelViews.push_back(view);
			for (auto& afield : field->additionalFields)
			{
				std::shared_ptr<DiagnosisFieldView> aview = DiagnosisFieldView::CreateView(app, d, afield);
				view->additionalViews.push_back(aview);
				// aview->Init();
				fields[afield] = aview;
			}
		}
	}
}

void DiagnosisPanel::Draw()
{
	ImGui::BeginChild("##fileName", ImVec2(300, ImGui::GetTextLineHeightWithSpacing() * 2.5), 0, ImGuiWindowFlags_HorizontalScrollbar);
	ImGui::SetWindowFontScale(2.0f);
	ImGui::TextUnformatted(titleLabel.c_str());
	ImGui::SetWindowFontScale(1.0f);
	ImGui::EndChild();
	ImGui::Spacing();

	ImGui::TextUnformatted(statusLabel.c_str());
	ImGui::Separator();

	for (auto &field_view : topLevelViews)
	{
		field_view->Draw();
		for (auto& afield : field_view->additionalViews)
		{
			afield->Draw();
		}
	}
}

void DiagnosisPanel::Update()
{
	if (!diagnoses) return;
	const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();

	const int count = diagnoses->GetDiagnosisCount();
	if (count <= 0) return;
	const bool isRunning = diagnoses->IsRunning();
	const int runningIdx = std::clamp(diagnoses->GetDiagnosisRunningIdx(), 0, count - 1);

	std::vector<double> prog(count);
	for (int j = 0; j < count; j++)
	{
		ADiagnosis* d = diagnoses->GetDiagnosis(j);
		prog[j] = d->GetProgress();
		progs[d] = (j == runningIdx) ? prog[j] : (j < runningIdx ? 1 : 0);
	}
	for (auto& [f, v] : fields) v->Update();

	if (!statusLocked)
	{
		if (isRunning)
		{
			const double p = prog[runningIdx];
			if (runningIdx != lastRunningIdx) started = (p < 0) ? -1 : now;
			else if (started == -1 && p >= 0) started = now;

			if (started == -1 || p <= 0) statusLabel = "Preparing diagnosis";
			else
			{
				int64_t elapsed = now - started;
				int64_t total = (int64_t)(elapsed / p);
				int64_t remaining = std::max<int64_t>(0, total - elapsed) + 1000;
				statusLabel = std::to_string(remaining / 1000) + "s remaining";
			}
		}
		else statusLabel = "Diagnosis Finished!";
	}
	lastRunningIdx = runningIdx;
}