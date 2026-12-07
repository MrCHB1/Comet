#include "Comet.h"
#include "App/MainWindow.h"
#include <string>
#include <curl/curl.h>
#include <filesystem>
#include "Utils.h"

#include "Debug/Logger.h"

namespace
{
	static inline Logger::LogCaller logger = Logger::GetCaller("Comet");
}

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW (link Shell32.lib, MSVC auto-links it via pragma below)
#pragma comment(lib, "Shell32.lib")
#endif

// returns the file passed on the command line (absolute, UTF-8), or "" if none
static std::string GetLaunchFile()
{
	std::filesystem::path p;

#ifdef _WIN32
	int argc = 0;
	LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argv)
	{
		if (argc >= 2) p = argv[1];
		LocalFree(argv);
	}
#endif

	if (p.empty()) return "";

	std::error_code ec;
	p = std::filesystem::absolute(p, ec);
	if (ec || !std::filesystem::is_regular_file(p, ec))
	{
		// REFACTOR: was an stderr print; now also carries the filesystem error message.
		logger.Error("Launch file is not usable ({}): {}", p.string(), ec.message());
		return "";
	}

	auto u8 = p.u8string();
	const std::string launchPath(u8.begin(), u8.end());
	logger.Info("Launching with file: {}", launchPath);
	return launchPath;
}

int main()
{
	logger.Info("\n************** STARTING UP **************\n");
	const std::string launchFile = GetLaunchFile();

	// find where Comet is and set the current dir to that so it can find the assets even if it was launched from somewhere else
	std::filesystem::path exeDir = Utils::GetExecutableDirectory();
	if (!exeDir.empty())
	{
		std::error_code ec;
		std::filesystem::current_path(exeDir, ec);
		// REFACTOR: routed through the logger; the app still runs with the inherited cwd on failure.
		if (ec)
			logger.Error("Failed to set the working directory to {}: {}", exeDir.string(), ec.message());
		else
			logger.Debug("Working directory set to {}", exeDir.string());
	}

	CURLcode curlResult = curl_global_init(CURL_GLOBAL_DEFAULT);
	if (curlResult != CURLE_OK)
	{
		// REFACTOR: was an stderr print; libcurl drives the updater, so this failure is fatal.
		logger.Error("Failed to initialize libcurl ({}): {}", static_cast<int>(curlResult), curl_easy_strerror(curlResult));
		return 1;
	}

	curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
	// REFACTOR: replaces the two raw std::cout lines below with one leveled line.
	logger.Info("libcurl {} initialized (SSL: {})", info->version, info->ssl_version ? info->ssl_version : "none");

	std::string cometVersion = COMET_VERSION;
	std::string versionSuffix = "";
	
	if (!cometVersion.empty() && cometVersion.back() == 'b')
	{
		cometVersion.pop_back();
		versionSuffix = "-Beta";
	}

	MainWindow mainWindow((std::string("Comet v")+cometVersion+versionSuffix).c_str());
	if (!mainWindow.IsGLReady())
	{
		logger.Error("Graphics subsystem is not ready - aborting startup");
		curl_global_cleanup();
		return 1;
	}
	mainWindow.SetLaunchOptions(WindowLaunchOptions{ .midi = launchFile });
	logger.Info("Startup complete - entering the main loop");
	mainWindow.Run();
	logger.Info("\n************** SHUTTING DOWN **************\n");

	curl_global_cleanup();
	return 0;
}