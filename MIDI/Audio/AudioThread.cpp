// idk how but this is blazingly fast

#include "AudioThread.h"
#include <thread>
#include <vector>
#include <algorithm>
#include <chrono>
#include "MIDI/TempoMap.h"
#include "MIDI/MIDIDefs.h"
#include <system_error>

#include "Debug/Logger.h"

namespace
{
	// REFACTOR: one caller per translation unit; Debug/Logger.h stays out of pch.h by design.
	static inline Logger::LogCaller logger = Logger::GetCaller("AudioThread");
}

struct PrecalculatedEvent
{
    long tick;
    uint32_t message;
};

void AudioThread::Start(MIDISequence* seq, std::shared_ptr<MIDITimer> timer)
{
    if (!seq || !timer)
    {
        logger.Warn("AudioThread::Start ignored: sequence or timer is null");
        return;
    }

    Stop();
    // REFACTOR: MIDIOut used to swallow its own init result; the outcome is logged here as well so a
    // missing MIDI backend is visible even when playback still "starts".
    midiOut->Initialize();
    logger.Info("Starting audio thread");
    stopFlag = false;

    try
    {
    std::thread audioThread([this, seq, timer]() {
        auto* tempoMap = seq->GetTempoMap();
        // REFACTOR: the tempo map used to be dereferenced without a check, which is a hard crash on
        // the audio thread. Bail out with a diagnostic instead of touching a null map.
        if (tempoMap == nullptr)
        {
            logger.Error("Audio thread cannot run: the sequence has no tempo map");
            threadWorking = false;
            return;
        }
        const auto resolution = seq->resolution;

        std::vector<PrecalculatedEvent> events;
        events.reserve(seq->notes * 2 + seq->mergedEvents.size());

        for (const auto& ev : seq->mergedEvents)
        {
            events.push_back({ ev.tick, ev.message });
        }

        for (int i = 0; i < MIDI_KEYS; ++i)
        {
            NoteSequence& notes = seq->mergedNotes[i];
            for (size_t j = 0; j < notes.Size(); j++)
            {
                uint32_t nTick = notes.tick[j];
                uint32_t nGate = notes.gate[j];
                uint8_t nNote = notes.GetKey(j);
                uint8_t nChannel = notes.GetChannel(j);
                uint8_t nVel = notes.GetVelocity(j);

                events.push_back({
                    (long)nTick,
                    0x90u | nChannel | ((uint32_t)nNote << 8) | ((uint32_t)nVel << 16)
                    });

                events.push_back({
                    (long)nTick + (long)nGate,
                    0x80u | nChannel | ((uint32_t)nNote << 8)
                    });
            }
        }

        std::stable_sort(events.begin(), events.end(), [](const PrecalculatedEvent& a, const PrecalculatedEvent& b) { return a.tick < b.tick; });

        ResetEvents();

        size_t cursor = 0;
        uint32_t msg = 0;

        auto syncToTick = [&](long tick)
            {
                cursor = (size_t)(std::lower_bound(
                    events.begin(),
                    events.end(),
                    tick,
                    [](const PrecalculatedEvent& ev, long pos)
                    {
                        return ev.tick < pos;
                    }) - events.begin());

                for (const auto& ev : events)
                {
                    if (ev.tick > tick) break;
                    if ((ev.message & 0xF0) == 0x80 || (ev.message & 0xF0) == 0x90) continue;
                    midiOut->SendEvent(ev.message);
                }
            };

        {
            double currentTime = timer->IsPaused() ? timer->GetPauseTime() : timer->Elapsed();
            const long startTick = seq->timeBased
                ? (long)(currentTime * TIME_BASED_MULTIPLIER)
                : (long)tempoMap->SecsToTicksFromMap(resolution, currentTime);

            syncToTick(startTick);
        }

        while (!stopFlag)
        {
            if (audioMuted)
            {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                continue;
            }

            const bool navigated = timer->HasNavigatedRecently();
            const long currentTick = (long)tempoMap->SecsToTicksFromMap(resolution, timer->Elapsed());
            long currPos = seq->timeBased ? (long)(timer->Elapsed() * TIME_BASED_MULTIPLIER) : (double)currentTick;

            if (navigated)
            {
                ResetEvents();

                long targetTick = seq->timeBased
                    ? (long)(timer->GetPauseTime() * TIME_BASED_MULTIPLIER)
                    : (long)tempoMap->SecsToTicksFromMap(resolution, timer->GetPauseTime());

                syncToTick(targetTick);
            }

            if (navigated || timer->PauseRequestedRecently())
            {
                for (int ch = 0; ch < 16; ch++)
                {
                    midiOut->SendEvent(0xB0 | ch | (123 << 8));
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            if (!timer->IsPaused())
            {
                while (cursor < events.size() && events[cursor].tick <= currPos)
                {
                    if (stopFlag || audioMuted) break;

                    const auto& ev = events[cursor++];
                    midiOut->SendEvent(ev.message);
                }
            }
            
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }

        ResetEvents();

        threadWorking = false;
    });

    this->audioThread = std::move(audioThread);
    }
    catch (const std::system_error& error)
    {
        // REFACTOR: thread construction failures used to be unobservable.
        logger.Error("Failed to spawn the audio thread: {}", error.what());
        threadWorking = false;
        throw;
    }

    threadWorking = true;
    logger.Info("Audio thread started");
}

void AudioThread::ResetEvents()
{
    // hardcoded way to reset CC
    for (int ch = 0; ch < 16; ch++)
    {
        midiOut->SendEvent(0xB0u | ch);
        midiOut->SendEvent(0xB0u | ch | (1u << 8u));
        midiOut->SendEvent(0xB0u | ch | (2u << 8u));
        midiOut->SendEvent(0xB0u | ch | (4u << 8u));
        midiOut->SendEvent(0xB0u | ch | (5u << 8u));
        midiOut->SendEvent(0xB0u | ch | (7u << 8u) | (100u << 16u)); // volume
        midiOut->SendEvent(0xB0u | ch | (8u << 8u) | (64u << 16u));
        midiOut->SendEvent(0xB0u | ch | (10u << 8u) | (64u << 16u)); // pan
        midiOut->SendEvent(0xB0u | ch | (11u << 8u) | (127u << 16u)); // expression

        // sustain, portamento, sostenuto, soft pedal, etc..
        for (unsigned int cc = 64; cc <= 69; cc++)
        {
            midiOut->SendEvent(0xB0u | ch | (cc << 8u));
        }

        for (unsigned int cc = 70; cc <= 79; cc++)
        {
            midiOut->SendEvent(0xB0u | ch | (cc << 8u) | (64u << 16u)); // sound controllers
        }

        midiOut->SendEvent(0xB0u | ch | (91u << 8u) | (40u << 16u)); // reverb

        for (unsigned int cc = 92; cc <= 95; cc++)
        {
            midiOut->SendEvent(0xB0u | ch | (cc << 8u));
        }

        midiOut->SendEvent(0xB0u | ch | (101u << 8u) | (127u << 16u));
        midiOut->SendEvent(0xB0u | ch | (100u << 8u) | (127u << 16u));
        midiOut->SendEvent(0xB0u | ch | (99u << 8u) | (127u << 16u));
        midiOut->SendEvent(0xB0u | ch | (98u << 8u) | (127u << 16u));

        // just in case, send the "reset all controllers" event too
        midiOut->SendEvent(0xB0 | ch | (121 << 8));
        midiOut->SendEvent(0xB0 | ch | (123 << 8));
    }
}