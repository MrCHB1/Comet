#include "SequenceFuncs.h"
#include <array>
#include <vector>

NoteSequence SequenceFuncs::FlattenSequence(
    std::vector<NoteSequence>&& tracks, size_t* outProcessed)
{
    if (outProcessed) *outProcessed = 0;
    if (tracks.empty()) return {};
    if (tracks.size() == 1) return std::move(tracks[0]);

    size_t totalSize = 0;
    for (const auto& t : tracks) totalSize += t.Size();

    NoteSequence result;
    if (totalSize == 0) return result;
    result.Resize(totalSize);

    struct Head { uint64_t key; size_t idx; }; // key = tick<<32 | trackIdx
    auto makeKey = [](uint32_t tick, uint32_t t) {
        return (uint64_t(tick) << 32) | t;
        };

    std::vector<Head> heap;
    heap.reserve(tracks.size());
    for (uint32_t i = 0; i < tracks.size(); i++)
        if (!tracks[i].Empty())
            heap.push_back({ makeKey(tracks[i].tick[0], i), 0 });

    auto siftDown = [&](size_t i) {
        const size_t n = heap.size();
        Head h = heap[i];
        for (;;) {
            size_t c = 2 * i + 1;
            if (c >= n) break;
            if (c + 1 < n && heap[c + 1].key < heap[c].key) ++c;
            if (heap[c].key >= h.key) break;
            heap[i] = heap[c];
            i = c;
        }
        heap[i] = h;
        };

    for (size_t i = heap.size() / 2; i-- > 0;) siftDown(i);

    size_t dst = 0;
    while (!heap.empty())
    {
        const uint32_t t = uint32_t(heap[0].key & 0xFFFFFFFFu);
        auto& src = tracks[t];
        const size_t n = src.Size();
        size_t i = heap[0].idx;

        // Runner-up key: everything from this track below it can be bulk-copied
        uint64_t limit = UINT64_MAX;
        if (heap.size() > 1) limit = heap[1].key;
        if (heap.size() > 2 && heap[2].key < limit) limit = heap[2].key;

        size_t j = i + 1;
        while (j < n && makeKey(src.tick[j], t) < limit) ++j;

        const size_t len = j - i;
        if (len == 1)
        {
            result.tick[dst] = src.tick[i];
            result.gate[dst] = src.gate[i];
            result.packed[dst] = src.packed[i];
        }
        else
        {
            std::copy_n(src.tick.data() + i, len, result.tick.data() + dst);
            std::copy_n(src.gate.data() + i, len, result.gate.data() + dst);
            std::copy_n(src.packed.data() + i, len, result.packed.data() + dst);
        }
        dst += len;
        if (outProcessed) (*outProcessed) += len;
        i = j;

        if (i < n)
        {
            heap[0].key = makeKey(src.tick[i], t);
            heap[0].idx = i;
        }
        else
        {
            // free this track's memory as soon as it's exhausted
            src = NoteSequence{};
            heap[0] = heap.back();
            heap.pop_back();
        }
        if (!heap.empty()) siftDown(0);
    }

    tracks.clear();
    return result;
}

std::array<NoteSequence, MIDI_KEYS> SequenceFuncs::DistributeNotes(NoteSequence&& notes, size_t* outNotesProcessed)
{
    if (outNotesProcessed) (*outNotesProcessed) = 0;

    std::array<NoteSequence, MIDI_KEYS> result{};
    const size_t numNotes = notes.Size();

    size_t counts[MIDI_KEYS]{};
    size_t offsets[MIDI_KEYS]{};

    for (size_t n = 0; n < numNotes; n++)
        counts[notes.GetKey(n)]++;

    for (size_t n = 0; n < MIDI_KEYS; n++)
        result[n].Resize(counts[n]);

    for (size_t i = 0; i < numNotes; ++i)
    {
        const uint8_t key = notes.GetKey(i);
        const size_t dst = offsets[key]++;

        result[key].tick[dst] = notes.tick[i];
        result[key].gate[dst] = notes.gate[i];
        result[key].packed[dst] = notes.packed[i];

        if (outNotesProcessed) (*outNotesProcessed)++;
    }

    notes.Clear();
    return result;
}

std::array<NoteSequence, MIDI_KEYS> SequenceFuncs::WindowedMergeAndDistribute(
    const std::vector<NoteSequence>& tracks, std::atomic<size_t>* outNotesProcessed)
{
	if (outNotesProcessed) (*outNotesProcessed) = 0;
    std::array<NoteSequence, MIDI_KEYS> result{};
    if (tracks.empty()) return result;

    size_t totalNotes = 0;
    for (const NoteSequence& track : tracks)
        totalNotes += track.Size();

    if (totalNotes == 0) return result;

    unsigned int hardwareThreads = std::thread::hardware_concurrency();
    if (hardwareThreads == 0) hardwareThreads = 8;
    const size_t workerCount = totalNotes < (1u << 20)
        ? 1
        : std::min<size_t>(MIDI_KEYS, hardwareThreads);

    if (tracks.size() == 1)
    {
        const NoteSequence& only = tracks[0];
        size_t counts[MIDI_KEYS]{};
        for (size_t i = 0; i < only.Size(); i++)
            counts[only.GetKey(i)]++;

        size_t cursor[MIDI_KEYS]{};
        for (size_t key = 0; key < MIDI_KEYS; key++)
            result[key].Resize(counts[key]);

        for (size_t i = 0; i < only.Size(); i++)
        {
            const uint8_t key = only.GetKey(i);
            const size_t pos = cursor[key]++;

            result[key].tick[pos] = only.tick[i];
            result[key].gate[pos] = only.gate[i];
            result[key].packed[pos] = only.packed[i];
        }

        // outside the hot loop lol, need max performance!!
		if (outNotesProcessed) (*outNotesProcessed) = only.Size();

        return result;
    }

    uint32_t maxTick = 0;
    for (const NoteSequence& track : tracks)
    {
        for (size_t i = 0; i < track.Size(); i++)
        {
            if (track.tick[i] > maxTick) maxTick = track.tick[i];
        }
    }

    // split timeline into windows, as notes from different tracks may overlap across the whole file
    constexpr size_t MIN_WINDOWS = 64;
    const uint64_t tickSpan = (uint64_t)maxTick + 1;
    size_t windowCount = MIN_WINDOWS;
    while (windowCount < (1u << 14) && tickSpan / windowCount >(4u << 20))
        windowCount *= 2;

    const uint64_t windowTicks = std::max<uint64_t>(1,
        (tickSpan + windowCount - 1) / windowCount);
    const size_t bucketCount = (size_t)MIDI_KEYS * windowCount;

    const size_t scatterWorkers = std::min<size_t>(workerCount, tracks.size());
    std::vector<std::vector<uint32_t>> localCounts(
        scatterWorkers, std::vector<uint32_t>(bucketCount, 0));

    auto trackWindow = [&](uint32_t tick)
        {
            return (size_t)std::min<uint64_t>(windowCount - 1,
                (uint64_t)tick / windowTicks);
        };

    auto scatterWorker = [&](size_t worker)
        {
            const size_t begin = tracks.size() * worker / scatterWorkers;
            const size_t end = tracks.size() * (worker + 1) / scatterWorkers;
            auto& counts = localCounts[worker];

            for (size_t t = begin; t < end; t++)
            {
                const NoteSequence& track = tracks[t];
                for (size_t i = 0; i < track.Size(); i++)
                    counts[(size_t)track.GetKey(i) * windowCount + trackWindow(track.tick[i])]++;
            }
        };

    if (scatterWorkers <= 1)
    {
        for (size_t i = 0; i < scatterWorkers; i++) scatterWorker(i);
    }
    else
    {
        std::vector<std::thread> workers;
        workers.reserve(scatterWorkers);
        for (size_t i = 0; i < scatterWorkers; i++)
            workers.emplace_back(scatterWorker, i);
        for (auto& worker : workers)
            if (worker.joinable()) worker.join();
    }

    std::vector<size_t> offsets(bucketCount, 0);
    std::vector<size_t> bucketTotals(bucketCount, 0);
    for (size_t key = 0; key < MIDI_KEYS; key++)
    {
        size_t running = 0;
        for (size_t w = 0; w < windowCount; w++)
        {
            const size_t bucket = key * windowCount + w;
            offsets[bucket] = running;

            size_t count = 0;
            for (const auto& local : localCounts)
                count += local[bucket];
            bucketTotals[bucket] = count;
            running += count;
        }

        result[key].Resize(running);
    }
    
    // each worker sequentially writes its own slice of every bucket
    std::vector<std::vector<size_t>> cursors(scatterWorkers, std::vector<size_t>(bucketCount, 0));
    for (size_t bucket = 0; bucket < bucketCount; bucket++)
    {
        size_t at = offsets[bucket];
        for (size_t worker = 0; worker < scatterWorkers; worker++)
        {
            cursors[worker][bucket] = at;
            at += localCounts[worker][bucket];
        }
    }

	// thread-local counters to avoid atomic contention in hot loops
    std::vector<size_t> threadLocalProgress(workerCount, 0);

    auto scatterNotes = [&](size_t worker)
        {
            const size_t begin = tracks.size() * worker / scatterWorkers;
            const size_t end = tracks.size() * (worker + 1) / scatterWorkers;
            auto& cursor = cursors[worker];

			size_t localProgress = threadLocalProgress[worker];
			constexpr size_t PROGRESS_UPDATE_INTERVAL = 256;
            size_t batchCounter = 0;

            for (size_t t = begin; t < end; t++)
            {
                const NoteSequence& track = tracks[t];
                for (size_t i = 0; i < track.Size(); i++)
                {
                    const size_t bucket =
                        (size_t)track.GetKey(i) * windowCount + trackWindow(track.tick[i]);
                    const size_t pos = cursor[bucket]++;
                    result[track.GetKey(i)].tick[pos] = track.tick[i];
                    result[track.GetKey(i)].gate[pos] = track.gate[i];
                    result[track.GetKey(i)].packed[pos] = track.packed[i];
                    
                    localProgress++;
                    if ((++batchCounter) >= PROGRESS_UPDATE_INTERVAL && outNotesProcessed)
                    {
						outNotesProcessed->fetch_add(batchCounter, std::memory_order_relaxed);
                        batchCounter = 0;
					}
                }
            }

            if (batchCounter > 0 && outNotesProcessed)
				outNotesProcessed->fetch_add(batchCounter, std::memory_order_relaxed);
        };

    if (scatterWorkers <= 1)
    {
        for (size_t i = 0; i < scatterWorkers; i++) scatterNotes(i);
    }
    else
    {
        std::vector<std::thread> workers;
        workers.reserve(scatterWorkers);
        for (size_t i = 0; i < scatterWorkers; i++)
            workers.emplace_back(scatterNotes, i);
        for (auto& worker : workers)
            if (worker.joinable()) worker.join();
    }

    std::atomic<size_t> nextBucket{ 0 };
	std::vector<size_t> sortProgress(workerCount, 0);

    auto sortWorker = [&]()
        {
            std::vector<uint32_t> histogram;
            std::vector<uint32_t> tmpTick;
            std::vector<uint32_t> tmpGate;
            std::vector<uint32_t> tmpPacked;

            size_t workerId = 0;
            {
                static thread_local size_t cachedWorkerId = 0;
				static std::atomic<size_t> workerIdCounter{ 0 };
				workerId = workerIdCounter.fetch_add(1, std::memory_order_relaxed);
				if (workerId >= workerCount) workerId = 0;
            }
			size_t& localProgress = sortProgress[workerId];
            size_t batchCounter = 0;
			constexpr size_t PROGRESS_UPDATE_INTERVAL = 32; // Coarser updates for sorting.

            auto bumpProgress = [&](size_t inc = 1)
            {
				localProgress += inc;
                if ((++batchCounter) >= PROGRESS_UPDATE_INTERVAL && outNotesProcessed)
                {
                    outNotesProcessed->fetch_add(batchCounter, std::memory_order_relaxed);
                    batchCounter = 0;
                }
            };

            size_t bucket;
            while ((bucket = nextBucket.fetch_add(1, std::memory_order_relaxed)) < bucketCount)
            {
                const size_t count = bucketTotals[bucket];
                if (count < 2)
                {
                    bumpProgress();
                    continue;
                }

                const size_t key = bucket / windowCount;
                const size_t w = bucket % windowCount;
                const size_t start = offsets[bucket];
                const uint64_t base = windowTicks * w;
                const size_t bins = (size_t)std::min<uint64_t>(windowTicks, tickSpan - base);
                if (bins == 0)
                {
                    bumpProgress();
					continue;
                }

                NoteSequence& notes = result[key];
                histogram.assign(bins, 0);

                for (size_t i = 0; i < count; i++)
                {
                    const size_t bin = (size_t)((uint64_t)notes.tick[start + i] - base);
                    histogram[bin < bins ? bin : bins - 1]++;
                }

                uint32_t running = 0;
                for (uint32_t& n : histogram)
                {
                    const uint32_t c = n;
                    n = running;
                    running += c;
                }

                tmpTick.resize(count);
                tmpGate.resize(count);
                tmpPacked.resize(count);

                for (size_t i = 0; i < count; i++)
                {
                    const uint32_t tick = notes.tick[start + i];
                    const size_t bin = (size_t)((uint64_t)tick - base);
                    const size_t pos = histogram[bin < bins ? bin : bins - 1]++;
                    tmpTick[pos] = tick;
                    tmpGate[pos] = notes.gate[start + i];
                    tmpPacked[pos] = notes.packed[start + i];
                }

                std::copy(tmpTick.begin(), tmpTick.end(), notes.tick.begin() + start);
                std::copy(tmpGate.begin(), tmpGate.end(), notes.gate.begin() + start);
                std::copy(tmpPacked.begin(), tmpPacked.end(), notes.packed.begin() + start);
                
                bumpProgress(count);
            }

            // flush remaining
            if (batchCounter > 0 && outNotesProcessed)
				outNotesProcessed->fetch_add(batchCounter, std::memory_order_relaxed);
        };

    if (workerCount <= 1)
    {
        sortWorker();
    }
    else
    {
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (size_t i = 0; i < workerCount; i++)
            workers.emplace_back(sortWorker);
        for (auto& worker : workers)
            if (worker.joinable()) worker.join();
    }

    return result;
}

void SequenceFuncs::ApplyTempoEvents(uint16_t ppq, TempoMap* tempoMap, NoteSequence& notes)
{
    const double MAX_SAFE_SECS = 42949.0;
    const size_t size = notes.Size();

    for (size_t i = 0; i < size; ++i)
    {
        long tick = notes.tick[i];

        double secs = tempoMap->TicksToSecsFromMap(ppq, tick);
        notes.tick[i] = std::lround(std::min(secs, MAX_SAFE_SECS) * TIME_BASED_MULTIPLIER);

        double endSecs = tempoMap->TicksToSecsFromMap(ppq, tick + notes.gate[i]);
        double gateSecs = endSecs - secs;
        notes.gate[i] = std::lround(gateSecs * TIME_BASED_MULTIPLIER);
    }
}