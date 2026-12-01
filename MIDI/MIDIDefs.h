#pragma once

#include <cstddef>

constexpr const int MIDI_KEYS = 256;
constexpr const int TIME_BASED_MULTIPLIER = 100000;

static constexpr bool IsSharp(size_t key)
{
	size_t k12 = key % 12;
	return k12 == 1 || k12 == 3 || k12 == 6 || k12 == 8 || k12 == 10;
}

constexpr const int RENDER_MIDI_KEYS = IsSharp(MIDI_KEYS - 1) ? MIDI_KEYS + 1 : MIDI_KEYS;

static inline size_t GetNumWhiteKeys(size_t start, size_t end)
{
	size_t count = 0;
	for (size_t i = start; i < end; i++)
	{
		if (IsSharp(i)) continue;
		count++;
	}
	return count;
}
