#pragma once

#include <cstring>
#include <ctime>
#include <format>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <filesystem>

class Logger
{
public:
	struct LoggerContext
	{
		std::filesystem::path saveFolder = "./logs/";
		size_t lineFlushFrequency = 32; // how many lines needed to write to a log file.
		size_t maxLinesPerFile = 1024; // max lines per log file.

		LoggerContext() = default;
		~LoggerContext() { Flush(); }

		void QueueLogLines(std::string_view lines)
		{
			// drop one trailing newline so "foo\n" is one line, not two
			if (lines.ends_with('\n')) lines.remove_suffix(1);

			size_t start = 0;
			while (true)
			{
				size_t end = lines.find('\n', start);
				std::string_view line = lines.substr(start, end == std::string_view::npos ? end : end - start);

				if (line.ends_with('\r')) line.remove_suffix(1); // handle \r\n
				QueueLine(line);

				if (end == std::string_view::npos) break;
				start = end + 1;
			}
		}

		void Flush()
		{
			if (pendingLines == 0 || !currLogFile.is_open()) return;
			currLogFile << pending;
			currLogFile.flush();
			linesInFile += pendingLines;
			pending.clear();
			pendingLines = 0;
		}
	private:
		struct LogTarget { std::filesystem::path path; size_t existingLines = 0; };
		
		std::ofstream currLogFile;
		std::string pending;
		size_t pendingLines = 0;
		size_t linesInFile = 0;

		void QueueLine(std::string_view line)
		{
			if (!currLogFile.is_open()) OpenNext();

			pending.append(line);
			pending.push_back('\n');
			++pendingLines;

			if (pendingLines >= lineFlushFrequency ||
				linesInFile + pendingLines >= maxLinesPerFile)
				Flush();

			if (linesInFile >= maxLinesPerFile)
				currLogFile.close();
		}

		void OpenNext()
		{
			LogTarget t = NextAvailableLogFile();
			currLogFile.open(t.path, std::ios::app);
			linesInFile = t.existingLines;
		}

		LogTarget NextAvailableLogFile() const
		{
			namespace fs = std::filesystem;
			constexpr std::string_view prefix = "Comet";

			std::error_code ec;
			fs::create_directories(saveFolder, ec);

			// find the most recently written log
			fs::path newest;
			fs::file_time_type newestTime;
			for (const auto& entry : fs::directory_iterator(saveFolder, ec))
			{
				if (!entry.is_regular_file(ec)) continue;
				const auto name = entry.path().filename().string();
				if (!name.starts_with(prefix) || entry.path().extension() != ".txt") continue;

				auto t = entry.last_write_time(ec);
				if (newest.empty() || t > newestTime) { newest = entry.path(); newestTime = t; }
			}

			if (!newest.empty())
			{
				size_t lineCount = 0;
				std::ifstream in(newest);
				std::string line;
				while (std::getline(in, line)) ++lineCount;
				if (lineCount < maxLinesPerFile) return { newest, lineCount };
			}

			char timestamp[32];
			FormatTimestamp(timestamp, true);
			auto path = saveFolder / std::format("{}_{}.txt", prefix, timestamp);
			for (int i = 1; std::filesystem::exists(path); ++i)
				path = saveFolder / std::format("{}_{}_{}.txt", prefix, timestamp, i);
			return { path, 0 };
		}
	};

	static inline LoggerContext Context;

	enum class Level : int
	{
		Trace = 0,
		Debug = 1,
		Info = 2,
		Warn = 3,
		Error = 4,
	};

	/// Compile-time floor. Release builds strip Trace/Debug, so those calls cost a single predictable branch.
#ifdef NDEBUG
	static constexpr Level MinimumLevel = Level::Info;
#else
	static constexpr Level MinimumLevel = Level::Trace;
#endif

	/// Runtime verbosity floor, defaulting to MinimumLevel.
	/// Lets a future config/CLI change verbosity without a rebuild.
	[[nodiscard]] static Level& Threshold() noexcept
	{
		static Level threshold = MinimumLevel;
		return threshold;
	}

	// NOTE: every helper below is deliberately declared BEFORE LogCaller. A nested type cannot see
	// members of its enclosing class that are declared after it, and LogCaller::Emit calls all of them.
private:
	/// Fixed-width level tags so console columns stay aligned.
	[[nodiscard]] static const char* LevelName(Level level) noexcept
	{
		switch (level)
		{
		case Level::Trace: return "TRACE";
		case Level::Debug: return "DEBUG";
		case Level::Info:  return "INFO";
		case Level::Warn:  return "WARN";
		case Level::Error: return "ERROR";
		}
		return "?????";
	}

	/// True when a line of this severity would actually be emitted.
	[[nodiscard]] static bool IsEnabled(Level level) noexcept
	{
		return static_cast<int>(level) >= static_cast<int>(Threshold());
	}

	/// Single shared mutex for every caller in the process.
	/// Function-local static: header-only, one instance program-wide, no static init order issues.
	[[nodiscard]] static std::mutex& SinkMutex() noexcept
	{
		static std::mutex mutex;
		return mutex;
	}

	/// Writes the timestamp of "now" as "YYYY/MM/DD HH:MM:SS".
	/// On any failure the buffer is emptied and the line is emitted without a timestamp -
	/// the logger must never be the reason a crash happens.
	/// @param buffer Caller-provided storage, at least 32 bytes; null-terminated on success.
	static void FormatTimestamp(char (&buffer)[32], bool dateOnly = false) noexcept
	{
		const std::time_t now = std::time(nullptr);
		std::tm localTime{};

#ifdef _MSC_VER
		if (localtime_s(&localTime, &now) != 0)
		{
			buffer[0] = '\0';
			return;
		}
#else
		const std::tm* result = std::localtime(&now);
		if (result == nullptr)
		{
			buffer[0] = '\0';
			return;
		}
		localTime = *result;
#endif

		// REFACTOR: the previous code passed localtime()'s result straight into strftime, which is
		// undefined behaviour (and a hard crash) whenever localtime() fails.
		if (std::strftime(buffer, sizeof(buffer), dateOnly ? "%Y-%m-%d" : "%Y/%m/%d %H:%M:%S", &localTime) == 0)
			buffer[0] = '\0';
	}

	/// Emits one fully formatted line.
	/// Warn/Error go to stderr, everything else to stdout. The format + write pair is serialized so
	/// concurrently logging threads (audio, generator, loader) cannot interleave within a line, and the
	/// stream is flushed immediately so the last line survives a subsequent abort/crash.
	/// @param level Severity used for routing and the level tag.
	/// @param name Caller name from GetCaller(); may be null.
	/// @param timestamp Preformatted timestamp, or an empty string to omit it.
	/// @param body Already-formatted message text.
	static std::string WriteLine(Level level, const char* name, const char* timestamp, std::string_view body)
	{
		static constexpr const char* LineFormat = "[{}][{}, {}] {}";
		static constexpr const char* LineFormatNoTime = "[{}][{}] {}";

		std::ostream& out = (level >= Level::Warn) ? std::cerr : std::cout;
		const char* displayName = (name != nullptr) ? name : "?";

		std::string str;
		std::lock_guard<std::mutex> lock(SinkMutex());
		if (timestamp[0] != '\0')
		{
			str = std::format(LineFormat, LevelName(level), displayName, timestamp, body) + '\n';
		}
		else
		{
			str = std::format(LineFormatNoTime, LevelName(level), displayName, body) + '\n';
		}

		out << str;
		out.flush();

		return str;
	}

public:
	/// Per-file handle returned by Logger::GetCaller(). Trivially copyable, holds no ownership.
	struct LogCaller
	{
		const char* name;
		LoggerContext* ctx;

		/// Verbose tracing, only compiled in for debug builds.
		/// @param message std::format pattern string.
		/// @param args Values substituted into the pattern.
		template <typename... Args>
		void Trace(const std::string& message, Args&&... args) const
		{
			Emit(Level::Trace, message, std::forward<Args>(args)...);
		}

		/// Development detail (retry attempts, phase milestones, thread starts).
		template <typename... Args>
		void Debug(const std::string& message, Args&&... args) const
		{
			Emit(Level::Debug, message, std::forward<Args>(args)...);
		}

		/// Normal lifecycle event (initialized, loaded, switched).
		template <typename... Args>
		void Info(const std::string& message, Args&&... args) const
		{
			Emit(Level::Info, message, std::forward<Args>(args)...);
		}

		/// Recovered or degraded state; the app keeps running but something is off.
		template <typename... Args>
		void Warn(const std::string& message, Args&&... args) const
		{
			Emit(Level::Warn, message, std::forward<Args>(args)...);
		}

		/// A path that will not work; routed to stderr.
		template <typename... Args>
		void Error(const std::string& message, Args&&... args) const
		{
			Emit(Level::Error, message, std::forward<Args>(args)...);
		}

		/// Prefer calling Info() where possible.
		template <typename... Args>
		void Log(const std::string& message, Args&&... args) const
		{
			Emit(Level::Info, message, std::forward<Args>(args)...);
		}

	private:
		template <typename... Args>
		void Emit(Level level, const std::string& message, Args&&... args) const
		{
			if (!Logger::IsEnabled(level))
				return;

			std::string body;
			if constexpr (sizeof...(args) == 0)
			{
				body = message;
			}
			else
			{
				try
				{
					body = std::vformat(message, std::make_format_args(args...));
				}
				catch (const std::format_error& error)
				{
					body = message;
					body += " <format error: ";
					body += error.what();
					body += '>';
				}
			}

			char timestamp[32];
			Logger::FormatTimestamp(timestamp);
			std::string line = Logger::WriteLine(level, name, timestamp, body);
			ctx->QueueLogLines(line);
		}
	};

	/// Creates the per-file logging handle.
	/// @param name Short module name shown in every line, e.g. "WindowSystem".
	/// @return A cheap by-value caller referencing @p name (which must outlive the caller).
	[[nodiscard]] static LogCaller GetCaller(const char* name)
	{
		return LogCaller{ .name = name, .ctx = &Context };
	}
};
