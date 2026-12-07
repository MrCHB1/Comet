#include "MIDIAudio.h"
#include "AudioThread.h"

#define MAESTRO_INCLUDE
#include "MaestroEngine.h"

#include "PrerenderEngine/PrerenderedEngine.h"
#ifdef _WIN32
#include "PrerenderEngine/BASSMIDI.h"
#endif
#include <iostream>

#include "Debug/Logger.h"

namespace
{
	// REFACTOR: one caller per translation unit; Debug/Logger.h stays out of pch.h by design.
	static inline Logger::LogCaller logger = Logger::GetCaller("MIDIAudio");
}

MIDIAudio::MIDIAudio()
{
	logger.Debug("Constructing the MIDI audio subsystem (MIDIOut, AudioThread, PrerenderedEngine, MaestroEngine)");
	midiOut = std::make_shared<MIDIOut>();
	audioEngines[AUDIO_ENGINE_INDEX(Realtime)] = std::make_unique<AudioThread>(midiOut);
	audioEngines[AUDIO_ENGINE_INDEX(Prerendered)] = std::make_unique<PrerenderedEngine>();
	audioEngines[AUDIO_ENGINE_INDEX(Maestro)] = std::make_unique<MaestroEngine>();
	logger.Info("MIDI audio subsystem constructed");
}

void MIDIAudio::SwitchEngine(AudioEngineType engine)
{
	if (engine == currentEngine || engine == AudioEngineType::Count)
		return;

	AudioEngine* oldEngine = GetCurrentEngine();
	MIDISequence* seq = oldEngine->seq;
	std::shared_ptr<MIDITimer> timer = oldEngine->timer;

	bool lastPlaying = oldEngine->IsPlaying();

	logger.Info("Switching audio engine from {} to {}", oldEngine->GetName(), static_cast<int>(engine));
	logger.Debug("Destroying the previous audio engine");
	oldEngine->Destroy();
	currentEngine = engine;

	AudioEngine* newEngine = GetCurrentEngine();
	logger.Debug("Initializing the new audio engine");
	newEngine->Initialize();

	// REFACTOR: Initialize() reports failure only through its own state, so the engine used to be
	// installed as current while silently dead. Surface that here without changing the control flow.
	if (!newEngine->IsSupported())
		logger.Warn("The selected audio engine reports itself as unsupported after Initialize()");

	if (lastPlaying)
	{
		Start(seq, timer);
	}
}

AudioEngineList& MIDIAudio::GetEngineList()
{
	return audioEngines;
}

YAML::Node MIDIAudio::GetSettings()
{
	YAML::Node node;
	node["currentEngine"] = static_cast<int>(currentEngine);
	YAML::Node enginesNode;
	for (size_t i = 0; i < audioEngines.size(); i++)
	{
		if (audioEngines[i])
		{
			enginesNode[audioEngines[i]->GetSerializationKey()] = audioEngines[i]->GetSettings();
		}
	}
	node["engines"] = enginesNode;
	return node;
}

void MIDIAudio::LoadSettings(const YAML::Node& node)
{
	if (!node) return;
	if (node["currentEngine"])
	{
		currentEngine = static_cast<AudioEngineType>(node["currentEngine"].as<int>());
	}
	if (node["engines"])
	{
		const auto& enginesNode = node["engines"];
		for (size_t i = 0; i < audioEngines.size(); ++i)
		{
			if (audioEngines[i])
			{
				std::string key = audioEngines[i]->GetSerializationKey();
				if (enginesNode[key])
				{
					audioEngines[i]->LoadSettings(enginesNode[key]);
				}
			}
		}
	}
}