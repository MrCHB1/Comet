#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

// memory-mapped file
class MappedFile
{
public:
	MappedFile() = default;
	~MappedFile() { Close(); }

	MappedFile(const MappedFile&) = delete;
	MappedFile& operator=(const MappedFile&) = delete;

	bool Open(const std::filesystem::path& path, std::string& error);
	void Close();

	const uint8_t* Data() const { return data; }
	size_t Size() const { return size; }
	bool IsOpen() const { return data != nullptr; }

	// hints to the OS, doesn't guarantee resident pages
	void Prefetch() const;

private:
#ifdef _WIN32
	void* fileHandle = nullptr;
	void* mappingHandle = nullptr;
#else
	int fd = -1;
#endif
	const uint8_t* data = nullptr;
	size_t size = 0;
};