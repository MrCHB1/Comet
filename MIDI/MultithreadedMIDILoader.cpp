#include "MultithreadedMIDILoader.h"
#include <filesystem>
#include <algorithm>
#include <execution>
#include <chrono>
#include "Sequence/SequenceFuncs.h"
#include "TempoMap.h"
#include "IO/BufferedByteReader.h"
#include "Utils.h"
#include "Concurrency/Utils.h"

#include "Debug/Logger.h"

namespace
{
	// REFACTOR: phase-level progress only. Per-track printing stays untouched (it slows loading down),
	// so this caller is used for load start, phase transitions and completion, nothing inside the loops.
	static inline Logger::LogCaller logger = Logger::GetCaller("MIDILoader");

	template <typename F>
	void WithBars(Progress* progress, std::vector<std::function<double()>> funcs, F&& func)
	{
		for (auto& f : funcs) progress->AddBar(f);
		func();
		progress->ClearBars();
	}

	// bounds-checked cursor over one track's bytes, should never overrun a track's end
	struct ByteCursor
	{
		const uint8_t* p = nullptr;
		const uint8_t* end = nullptr;

		bool AtEnd() const { return p >= end; }
		size_t Remaining() const { return static_cast<size_t>(end - p); }

		uint8_t Byte()
		{
			return p < end ? *p++ : 0;
		}

		void Skip(size_t count)
		{
			p = count >= Remaining() ? end : p + count;
		}

		uint32_t VLQ()
		{
			uint32_t value = 0;
			for (int i = 0; i < 4 && p < end; i++)
			{
				const uint8_t b = *p++;
				value = (value << 7) | (b & 0x7F);
				if ((b & 0x80) == 0) break;
			}
			return value;
		}
	};
}

MultithreadedMIDILoader::MultithreadedMIDILoader(const char* file) : AbstractMIDILoader(file)
{
	this->file = std::string(file);
	is = nullptr;
}

MultithreadedMIDILoader::MultithreadedMIDILoader(std::shared_ptr<InputStream> is)
	: MultithreadedMIDILoader("")
{
	this->is = is;
}

std::unique_ptr<MIDISequence> MultithreadedMIDILoader::Load(bool timeBasedLoading)
{
	running = true;
	std::unique_ptr<MIDISequence> seq;

	tracksProcessed = 0;

	// REFACTOR: single start line per load (no per-track output), used to time the whole operation.
	const auto loadStart = std::chrono::steady_clock::now();
	logger.Info("Loading MIDI: {}", file.empty() ? std::string("<stream>") : file);

	const uint8_t* data = nullptr;
	size_t dataSize = 0;

	if (!file.empty())
	{
#if __cplusplus >= 202002L
		auto path = std::filesystem::path(reinterpret_cast<const char8_t*>(file.c_str()));
#else
		auto path = std::filesystem::u8path(file);
#endif

		std::string mapError;
		mappedFile = std::make_unique<MappedFile>();
		if (mappedFile->Open(path, mapError))
		{
			mappedFile->Prefetch();
			data = mappedFile->Data();
			dataSize = mappedFile->Size();
		}
		else
		{
			std::cout << "Memory mapping failed (" << mapError << "), reading the file instead." << std::endl;
			mappedFile.reset();

			std::ifstream stream(path, std::ios::in | std::ios::binary);
			if (!stream.is_open()) throw std::runtime_error("Failed to open file");

			stream.seekg(0, std::ios::end);
			const std::streamoff fileSize = stream.tellg();
			stream.seekg(0, std::ios::beg);
			if (fileSize <= 0) throw std::runtime_error("The file is empty.");

			ownedBytes.resize((size_t)fileSize);
			stream.read(reinterpret_cast<char*>(ownedBytes.data()), fileSize);
			if (!stream) throw std::runtime_error("Failed to read file");

			data = ownedBytes.data();
			dataSize = ownedBytes.size();
		}

		seq = std::make_unique<MIDISequence>("TODO");
	}
	else
	{
		seq = std::make_unique<MIDISequence>();

		std::shared_ptr<std::ifstream> stream = is->GetStream();
		stream->clear();
		stream->seekg(0, std::ios::beg);
		ownedBytes.assign(std::istreambuf_iterator<char>(*stream), std::istreambuf_iterator<char>());
		if (ownedBytes.empty()) throw std::runtime_error("The stream is empty.");

		data = ownedBytes.data();
		dataSize = ownedBytes.size();
	}

	SetName("Loading MIDI File...");
	// REFACTOR: phase milestone (Debug, not Info) so it only shows in verbose/debug builds.
	logger.Debug("MIDI phase: parsing header ({} bytes)", dataSize);

#pragma region Header Parse
	if (dataSize < 14 || ToInt(const_cast<uint8_t*>(data)) != 0x4D546864)
		throw std::runtime_error("Invalid header");
	if (ToInt(const_cast<uint8_t*>(data + 4)) != 6)
		throw std::runtime_error("Invalid header length");

	uint8_t* hdrP = const_cast<uint8_t*>(data + 8);
	const uint16_t format = ToShort(hdrP); hdrP += 2;
	const uint16_t tracks = ToShort(hdrP); hdrP += 2;
	seq->trackCount = tracks;
	seq->resolution = ToShort(hdrP);
	(void)format;
	logger.Debug("MIDI phase: header parsed ({} tracks, resolution {})", tracks, seq->resolution);
#pragma endregion

#pragma region Sequential Track Ingestion

	std::vector<RawTrackChunk> rawChunks;
	rawChunks.reserve(tracks);

	{
		uint16_t i = 0;

		const auto& progress = [this, &i, tracks]() { return (double)i / (double)tracks; };
		AddBar(progress);

		size_t offset = 14;
		for (; i < tracks; ++i)
		{
			SetName((std::string("Indexing track ") + std::to_string(i + 1) + "/" + std::to_string(tracks)).c_str());

			if (!running) { ClearBars(); return nullptr; }
			
			// some writers pad between chunks; find the next MTrk instead of assuming
			while (offset + 8 <= dataSize && std::memcmp(data + offset, "MTrk", 4) != 0) offset++;
			if (offset + 8 > dataSize) break;

			size_t trackLength = (size_t)ToInt(const_cast<uint8_t*>(data + offset + 4));
			const size_t start = offset + 8;
			if (start + trackLength > dataSize)
			{
				std::cout << "  Track " << (i + 1) << " is shorter than its header says; reading to the end." << std::endl;
				trackLength = dataSize - start;
			}

			RawTrackChunk chunk;
			chunk.data = data + start;
			chunk.length = trackLength;
			chunk.index = i;
			rawChunks.push_back(chunk);

			offset = start + trackLength;
		}

		ClearBars();
	}
	
#pragma endregion

#pragma region Parallel Track Parsing
	const size_t trackCount = rawChunks.size();
	std::vector<ParsedTrack> parsedTrackResults(trackCount);
	std::atomic<size_t> processedTracks{ 0 };

	logger.Debug("MIDI phase: parsing {} track(s)", trackCount);

	if (trackCount > 0)
	{
		unsigned int hardwareThreads = std::thread::hardware_concurrency();
		if (hardwareThreads == 0) hardwareThreads = 16;
		size_t limit = hardwareThreads;

		const size_t bytesPerTrack = trackCount ? dataSize / trackCount : 0;
		if (trackCount > 256 && bytesPerTrack < 4096)
			limit = 1;

		const size_t numThreads = std::min<size_t>(trackCount, limit);

		AddBar([&]()
			{
				return trackCount == 0 ? 1.0
					: (double)processedTracks.load(std::memory_order_relaxed) / (double)trackCount;
			});

		std::atomic<size_t> nextTrack{ 0 };
		std::vector<std::thread> workers;
		workers.reserve(numThreads);

		try
		{
			for (size_t workerIdx = 0; workerIdx < numThreads; workerIdx++)
			{
				workers.emplace_back([this, &rawChunks, &parsedTrackResults, &nextTrack, trackCount]()
					{
						const size_t BLOCK = trackCount > 2048 ? 32 : 1;
						size_t start;
						while ((start = nextTrack.fetch_add(BLOCK, std::memory_order_relaxed)) < trackCount)
						{
							const size_t end = std::min(trackCount, start + BLOCK);
							for (size_t idx = start; idx < end; idx++)
							{
								if (!running) break;
								parsedTrackResults[idx] = ParseTrackData(rawChunks[idx]);
								tracksProcessed.fetch_add(1, std::memory_order_relaxed);
							}
						}
					});
			}
		}
		catch (...)
		{
			running = false;
			for (auto& worker : workers)
			{
				if (worker.joinable()) worker.join();
			}
			throw;
		}

		for (auto& worker : workers)
		{
			if (worker.joinable()) worker.join();
		}

		ClearBars();
	}

	if (!running) return nullptr;
#pragma endregion

#pragma region Sequential Assembly 

	std::vector<int> illegalTracks{};
	
	int noteTrackIdx = 0;
	int trackIdx = 0;

	std::vector<NoteSequence> notesToMerge;
	notesToMerge.reserve((size_t)tracks);

	std::vector<std::vector<MIDIMessageEvent>> eventsToMerge;
	eventsToMerge.reserve((size_t)tracks);

	for (auto& trackRes : parsedTrackResults)
	{
		if (!running) return seq;
		seq->length = std::max(seq->length, trackRes.length);

		if (trackRes.multiChannel)
			illegalTracks.push_back(trackIdx);

		if (!trackRes.notes.Empty())
		{
			seq->notes += trackRes.notes.Size();

			const uint32_t trackMask = NOTE_TRACK_MASK << NOTE_TRACK_BIT_IDX;
			for (uint32_t& packed : trackRes.notes.packed)
				packed = (packed & ~trackMask)
				| ((noteTrackIdx & NOTE_TRACK_MASK) << NOTE_TRACK_BIT_IDX);

			noteTrackIdx++;
			notesToMerge.push_back(std::move(trackRes.notes));
		}

		if (!trackRes.messages.empty())
		{
			eventsToMerge.push_back(std::move(trackRes.messages));
		}

		if (!trackRes.tempos.empty())
		{
			seq->tempos.insert(seq->tempos.end(), trackRes.tempos.begin(), trackRes.tempos.end());
		}

		if (!trackRes.timeSignatures.empty())
		{
			seq->timeSignatures.insert(seq->timeSignatures.end(), trackRes.timeSignatures.begin(), trackRes.timeSignatures.end());
		}
		else
		{
			seq->timeSignatures.emplace_back(0, 4, 4);
		}

		trackIdx++;
	}
#pragma endregion

#pragma region Post-processing & Merging
	seq->noteTrackCount = noteTrackIdx;
	std::cout << "\nLoaded all tracks, sorting tempo events." << std::endl;
	SetName("Starting event preprocessing");
	auto& tempos = seq->tempos;
	auto& timeSignatures = seq->timeSignatures;
	std::sort(std::execution::par_unseq, tempos.begin(), tempos.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
	std::sort(std::execution::par_unseq, timeSignatures.begin(), timeSignatures.end(), [](auto& a, auto& b) { return a.tick < b.tick; });

	// handle edge cases for tempos
	if (tempos.empty())
	{
		tempos.emplace_back(0, 120.0);
	}
	else if (tempos.front().tick > 0)
	{
		tempos.insert(tempos.begin(), TempoEvent(0, 120.0));
	}

	if (timeSignatures.empty())
	{
		timeSignatures.emplace_back(0, 4, 4);
	}
	else if (timeSignatures.front().tick > 0)
	{
		timeSignatures.insert(timeSignatures.begin(), TimeSignatureEvent(0, 4, 4));
	}

	std::cout << "  Parsing finished! Merging events..." << std::endl;

	std::vector<MIDIMessageEvent> mergedEvents;

	{
		// didn't know we could use AND define enums in local scopes, the more you know lol
		enum
		{
			Notes,
			Events
		} mergeStage = Notes;

		size_t total = 0;
		// notesProcessed is atomic because the merge function can be called from multiple threads,
		// but eventsProcessed is not because the merge function is called from a single thread.
		std::atomic<size_t> notesProcessed{ 0 };
		std::size_t eventsProcessed = 0;

		WithBars(this,
			{
				[&]()
				{
					double processed = (double)(mergeStage == Notes ? notesProcessed.load() : eventsProcessed);
					return processed / (double)total;
				}
			},
			[&]()
			{
				SetName("Merging notes...");
				total = seq->notes;
				seq->mergedNotes = SequenceFuncs::WindowedMergeAndDistribute(std::move(notesToMerge), &notesProcessed);
				notesToMerge.clear();

				total = 0;
				SetName("Merging events...");
				for (const std::vector<MIDIMessageEvent>& evs : eventsToMerge)
					total += evs.size();
				mergedEvents = SequenceFuncs::FlattenSequence(std::move(eventsToMerge), &eventsProcessed);
			});
	}
	
	if (!running) return nullptr;

	std::cout << "  Finishing up" << std::endl;
	SetName("Finishing up...");
	seq->mergedEvents = std::move(mergedEvents);

	SetName("Building tempo map...");
	seq->tempoMap = std::make_unique<TempoMap>();
	seq->tempoMap->RebuildTempoMap(seq.get());

	if (!running) return nullptr;

#pragma region Time-based loading if enabled
	if (timeBasedLoading)
	{
		std::cout << "Applying tempo events..." << std::endl;
		std::cout << "  Processing notes" << std::endl;
		TempoMap* tempoMap = seq->GetTempoMap();
		for (auto& notes : seq->mergedNotes)
		{
			SequenceFuncs::ApplyTempoEvents(seq->resolution, tempoMap, notes);
		}
		std::cout << "  Processing events" << std::endl;
		SequenceFuncs::ApplyTempoEvents(seq->resolution, tempoMap, seq->mergedEvents);
		SequenceFuncs::ApplyTempoEvents(seq->resolution, tempoMap, seq->timeSignatures);
	}
	seq->timeBased = timeBasedLoading;
#pragma endregion

	SetName("Indexing note blocks...");

	size_t blockProgress = 0;
	WithBars(this,
		{ [this, &blockProgress, &seq]() { return (double)blockProgress / (double)seq->notes; } },
		[&]()
		{
			std::array<std::vector<NoteBlock>, MIDI_KEYS> noteBlockArray{};

			size_t key = 0;
			for (const NoteSequence& notes : seq->mergedNotes)
			{
				if (!running) return;

				std::vector<NoteBlock> blocks{};
				blocks.reserve((notes.Size() + NOTE_BLOCK_SIZE - 1) / NOTE_BLOCK_SIZE);

				uint32_t blockMin = (uint32_t)(-1); // funny underflow hack
				uint32_t blockMax = 0;

				for (size_t i = 0; i < notes.Size(); ++i)
				{
					if (!running) return;

					uint32_t tick = notes.tick[i];
					uint32_t tickEnd = tick + notes.gate[i];

					blockMin = std::min(blockMin, tick);
					blockMax = std::max(blockMax, tickEnd);

					++blockProgress;

					if ((i + 1) % NOTE_BLOCK_SIZE == 0)
					{
						blocks.emplace_back(blockMin, blockMax);
						blockMin = (uint32_t)(-1);
						blockMax = 0;
					}
				}

				if (notes.Size() % NOTE_BLOCK_SIZE != 0)
				{
					blocks.emplace_back(blockMin, blockMax);
				}

				noteBlockArray[key++] = std::move(blocks);
			}
			seq->noteBlocks = std::move(noteBlockArray);
		});

	if (!running) return nullptr;

	SetName("Done!");
	// REFACTOR: single completion line carrying the timing, instead of scattering per-phase prints.
	logger.Info("Finished loading {} in {:.1f} ms ({} notes, {} tracks)",
		file.empty() ? std::string("<stream>") : file,
		std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - loadStart).count(),
		seq->notes, seq->trackCount);
	std::cout << "MIDI has successfully loaded." << std::endl;
	std::cout << "  " << seq->tempos.size() << " Tempo events" << std::endl;
	std::cout << "  " << seq->timeSignatures.size() << " Time signature events" << std::endl;
	std::cout << "  Notes: " << seq->notes << std::endl;
	std::cout << "  Duration: " << seq->CalcLengthMilliseconds() << "ms" << std::endl;

	if (!illegalTracks.empty())
	{
		std::cout << "  Note events with different channel was mixed in Track ";
		for (int i = 0; i < illegalTracks.size(); i++)
		{
			if (i != 0)
			{
				std::cout << ((i == illegalTracks.size() - 1) ? " and " : ", ");
			}
			std::cout << illegalTracks[i];
		}
		std::cout << ". This means this MIDI can't be loaded in Domino :(" << std::endl;
	}

#pragma endregion
	return seq;
}

AbstractMIDILoader::ParsedTrack MultithreadedMIDILoader::ParseTrackData(RawTrackChunk& chunk)
{
	ByteCursor cursor{ chunk.data, chunk.data + chunk.length };

	thread_local std::array<uint32_t, MIDI_KEYS << 4> stackHead{};
	thread_local std::array<uint32_t, MIDI_KEYS << 4> stackGen{};
	thread_local std::vector<uint32_t> noteNext;
	thread_local uint32_t stackGeneration = 0;

	noteNext.clear();
	if (++stackGeneration == 0)
	{
		stackGen.fill(0);
		stackGeneration = 1;
	}

	auto headOf = [](uint32_t slot)
	{
		return stackGen[slot] == stackGeneration ? stackHead[slot] : UINT32_MAX;
	};

	uint32_t currTick = 0;
	uint8_t prevCommand = 0;
	bool ended = false;

	uint8_t firstChannel = 255;

	ParsedTrack midiTrack;

	const size_t reserveCount = chunk.length / 8 + 16;
	midiTrack.notes.Reserve(reserveCount);

	auto addNoteOn = [&](uint8_t channel, uint8_t key, uint8_t vel)
		{
			if (key >= MIDI_KEYS) return;

			const uint32_t slot = ((uint32_t)key << 4) | channel;

			if (vel > 0)
			{
				const uint32_t open = headOf(slot);
				const uint32_t id = (uint32_t)midiTrack.notes.Size();
				midiTrack.notes.Emplace(chunk.index, channel, currTick, key, (uint32_t)(-1), vel);
				noteNext.push_back(open);
				stackGen[slot] = stackGeneration;
				stackHead[slot] = id;
			}
			else
			{
				const uint32_t n = headOf(slot);
				if (n == UINT32_MAX) return;

				stackHead[slot] = noteNext[n];
				const uint32_t gate = currTick - midiTrack.notes.tick[n];
				midiTrack.notes.gate[n] = gate;
			}
		};

	size_t eventCount = 0;
	while (!ended && !cursor.AtEnd())
	{
		if ((++eventCount & 0xFFF) == 0 && !running.load(std::memory_order_relaxed)) break;
		currTick += cursor.VLQ();
		if (cursor.AtEnd()) break;

		uint8_t command = cursor.Byte();
		if (command < 0x80)
		{
			if (prevCommand == 0) continue; // stray data byte with no status to attach it to
			cursor.p--;
			command = prevCommand;
		}
		prevCommand = command;

		const uint8_t channel = command & 0x0F;

		if (!midiTrack.multiChannel && (command & 0xF0) >= 0x80 && (command & 0xF0) <= 0xE0)
		{
			if (firstChannel == 255)
			{
				firstChannel = channel;
			}
			else if (firstChannel != channel)
			{
				midiTrack.multiChannel = true;
			}
		}

		switch (command & 0xF0)
		{
		case 0x80:
		{
			if (cursor.Remaining() < 2) { ended = true; break; }
			const uint8_t key = cursor.Byte();
			cursor.Skip(1);

			if (key >= MIDI_KEYS) continue;

			const uint32_t slot = ((uint32_t)key << 4) | channel;
			const uint32_t n = headOf(slot);
			if (n != UINT32_MAX)
			{
				stackHead[slot] = noteNext[n];
				const uint32_t gate = currTick - midiTrack.notes.tick[n];
				midiTrack.notes.gate[n] = gate;
			}

			continue;
		}
		case 0x90:
		{
			if (cursor.Remaining() < 2) { ended = true; break; }
			const uint8_t key = cursor.Byte();
			const uint8_t vel = cursor.Byte();

			addNoteOn(channel, key, vel);

			// Dense black MIDI writes long runs of note-ons at the same tick with running
			// status. Parsing those as one tight loop skips a VLQ and a switch per note.
			if (vel > 0)
			{
				const uint8_t status = (uint8_t)(0x90 | channel);
				while (cursor.Remaining() >= 3 && cursor.p[0] == 0x00)
				{
					uint8_t runKey;
					uint8_t runVel;
					size_t advance;

					if (cursor.p[1] < 0x80)
					{
						if (cursor.p[2] >= 0x80) break;
						runKey = cursor.p[1];
						runVel = cursor.p[2];
						advance = 3;
					}
					else if (cursor.p[1] == status)
					{
						if (cursor.Remaining() < 4 || cursor.p[2] >= 0x80 || cursor.p[3] >= 0x80) break;
						runKey = cursor.p[2];
						runVel = cursor.p[3];
						advance = 4;
					}
					else
					{
						break;
					}

					// Velocity zero is a note-off: leave it to the main loop.
					if (runVel == 0) break;

					cursor.p += advance;
					if (((++eventCount) & 0xFFF) == 0 && !running.load(std::memory_order_relaxed))
					{
						ended = true;
						break;
					}
					addNoteOn(channel, runKey, runVel);
				}
			}
			continue;
		}
		case 0xA0:
		case 0xB0:
		case 0xE0:
		{
			if (cursor.Remaining() < 2) { ended = true; break; }
			const uint8_t data1 = cursor.Byte();
			const uint8_t data2 = cursor.Byte();

			if (loadOnlyNotes) continue;

			midiTrack.messages.emplace_back(
				currTick,
				((uint32_t)data2 << 16) | ((uint32_t)data1 << 8) | (uint32_t)command
			);
			continue;
		}

		case 0xC0:
		case 0xD0:
		{
			if (cursor.AtEnd()) { ended = true; break; }
			const uint8_t data1 = cursor.Byte();

			if (loadOnlyNotes) continue;

			midiTrack.messages.emplace_back(
				currTick,
				((uint32_t)data1 << 8) | (uint32_t)command
			);
			continue;
		}
		case 0xF0:
		{
			if (command == 0xFF)
			{
				if (cursor.AtEnd()) { ended = true; break; }
				const uint8_t type = cursor.Byte();
				const uint32_t len = cursor.VLQ();

				switch (type)
				{
				case 0x2F:
					ended = true;
					continue;
				case 0x51:
					if (len == 3 && cursor.Remaining() >= 3)
					{
						const long msec = ((long)cursor.Byte() << 16) | ((long)cursor.Byte() << 8) | (long)cursor.Byte();
						// A zero tempo is how damaged files stop time; ignore it instead of
						// dropping the rest of the track.
						if (msec > 0) midiTrack.tempos.emplace_back(currTick, 6.0e7 / (double)msec);
					}
					else
					{
						cursor.Skip(len);
					}
					continue;
				case 0x58:
					if (len == 4 && cursor.Remaining() >= 4)
					{
						const uint8_t numerator = cursor.Byte();
						const uint8_t denominator = (uint8_t)(1 << cursor.Byte());
						cursor.Skip(2);
						midiTrack.timeSignatures.emplace_back(currTick, numerator, denominator);
					}
					else
					{
						cursor.Skip(len);
					}
					continue;
				case 0x59:
					if (len >= 2 && cursor.Remaining() >= 2)
					{
						const int8_t sharpsFlats = (int8_t)cursor.Byte();
						const bool minor = cursor.Byte() != 0;
						cursor.Skip(len - 2);
					}
					else
					{
						cursor.Skip(len);
					}
					continue;
				case 0x03:
				{
					cursor.Skip(len);
					continue;
				}
				case 0x0A:
					cursor.Skip(len);
					continue;
				default:
					cursor.Skip(len);
					continue;
				}
			}

			if (command == 0xF0 || command == 0xF7)
			{
				const uint32_t len = cursor.VLQ();
				cursor.Skip(len);
				continue;
			}

			if (command == 0xF2)
			{
				cursor.Skip(2);
				continue;
			}

			if (command == 0xF3)
			{
				cursor.Skip(1);
				continue;
			}

			continue;
		}
		default:
			continue;
		}
	}

	midiTrack.length = currTick;
	return midiTrack;
}

uint32_t MultithreadedMIDILoader::ReadVLQ(const uint8_t*& bytesPtr)
{
	uint32_t vlq = 0;
	while (true)
	{
		uint8_t b = *bytesPtr++;
		vlq = (vlq << 7) | ((uint32_t)(b & 0x7F));
		if (!(b & 0x80)) break;
	}
	return vlq;
}