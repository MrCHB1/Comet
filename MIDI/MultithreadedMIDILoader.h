#pragma once

#include "AbstractMIDILoader.h"
#include <string>
#include <memory>
#include <vector>
#include <array>
#include <future>
#include "MIDISequence.h"
#include "IO/MappedFile.h"

class BufferedByteReader;
class MappedFile;

class MultithreadedMIDILoader : public AbstractMIDILoader
{
public:
	MultithreadedMIDILoader(const char* file);
	MultithreadedMIDILoader(std::shared_ptr<InputStream> is);
	~MultithreadedMIDILoader()
	{
		Stop();
	}

	std::unique_ptr<MIDISequence> Load(bool timeBasedLoading = false) override;

	void Stop() override
	{
		AbstractMIDILoader::Stop();
		running = false;
	}

private:
	std::string file;
	std::shared_ptr<InputStream> is;
	std::shared_ptr<ProgressInputStream> pis;
	std::mutex fileMutex;

	std::atomic<bool> running{ false };
	std::atomic<size_t> tracksProcessed{ 0 };

	// context structure holding raw track bytes before processing
	struct RawTrackChunk
	{
		const uint8_t* data = nullptr;
		size_t length = 0;
		size_t index = 0;
	};

	// isolated worker task to optimize cache usage and eliminate synchronization locks
	ParsedTrack ParseTrackData(RawTrackChunk& chunk);
	uint32_t ReadVLQ(const uint8_t*& bytesPtr);

	std::unique_ptr<MappedFile> mappedFile;
	std::vector<uint8_t> ownedBytes;
};