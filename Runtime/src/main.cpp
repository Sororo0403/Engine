#include "core/Engine.h"
#include "core/Logger.h"
#include "gameplay/GameLaunchArguments.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/StringConversion.h"
#include "scene/RuntimeScene.h"
#include "scene/SceneSerializer.h"
#include "scripting/LuaScript.h"
#include <Windows.h>
#include <exception>
#include <fstream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace {
constexpr bool kEnableDebugLines = false;

struct LaunchOptions {
	std::optional<GameScriptSaveLocation> saveLocation;
	bool showErrorDialog{};
};

LaunchOptions ReadLaunchOptions(std::wstring_view arguments) {
	if (arguments == GameLaunchArguments::EditorFresh)
		return {std::nullopt, false};
	if (arguments == GameLaunchArguments::EditorTest)
		return {GameScriptSaveLocation::EDITOR_TEST, false};
	return {GameScriptSaveLocation::GAME, true};
}

/// <summary>
/// 起動ウィンドウを作らず、実行ファイルと同じ場所へビルド構成と対応形式を記録する
/// </summary>
/// <returns>0:成功 1:ファイルを記録できない</returns>
int WriteBuildInfo() {
	try {
#ifdef _DEBUG
		const char *configuration = "Debug";
#else
		const char *configuration = "Release";
#endif
#ifdef _M_X64
		const char *architecture = "x64";
#else
		const char *architecture = "unsupported";
#endif
		std::ofstream file(PathUtils::GetExecutableDirectory() /
		                       L"Runtime.build.json",
		                   std::ios::binary | std::ios::trunc);
		file << "{\"configuration\":\"" << configuration
		     << "\",\"architecture\":\"" << architecture
		     << "\",\"gameConfigVersion\":" << GameConfig::kCurrentVersion
		     << ",\"sceneVersion\":" << SceneSerializer::kCurrentVersion
		     << ",\"scriptApiVersion\":" << LuaScript::kApiVersion
		     << ",\"requiresDebugLineShaders\":" << std::boolalpha
		     << kEnableDebugLines << "}\n";
		file.close();
		return file ? 0 : 1;
	} catch (const std::exception &) {
		return 1;
	}
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR commandLine, int) {
	const std::wstring_view arguments = commandLine ? commandLine : L"";
	if (arguments == L"--write-build-info") {
		return WriteBuildInfo();
	}
	const auto launch = ReadLaunchOptions(arguments);

	GameConfig game;
	std::string error;
	const auto executableDirectory = PathUtils::GetExecutableDirectory();

	if (!game.Load(executableDirectory / L"game.json", error)) {
		// Engine::Runの前に失敗した場合も、配布結果画面から原因を読めるようにする。
		if (!executableDirectory.empty() &&
		    Logger::Initialize(PathUtils::ToUtf8(executableDirectory / L"logs" /
		                                         L"Engine.log"))) {
			Logger::Error("Could not load game.json: " + error);
			Logger::Finalize();
		}
		if (launch.showErrorDialog) {
			const auto text = StringConversion::Utf8ToWide(error);
			MessageBoxW(nullptr, text.c_str(), L"Could not start game",
			            MB_OK | MB_ICONERROR);
		}
		return -1;
	}

	EngineConfig config;
	config.windowTitle = StringConversion::Utf8ToWide(game.title);
	config.windowWidth = game.width;
	config.windowHeight = game.height;
	config.fullscreen = game.fullscreen;
	config.verticalSync = game.verticalSync;
	config.enableUI = false;
	config.enableDebugLines = kEnableDebugLines;
	config.enableGamepad = game.gamepadEnabled;
	const auto result = Engine::Run(config, [&game, saveLocation = launch.saveLocation](const EngineContext &context) {
		return std::make_unique<RuntimeScene>(context, std::move(game), saveLocation);
	});

	if (result != 0 && launch.showErrorDialog) {
		MessageBoxW(nullptr, L"Could not run the game. See logs/Engine.log.",
		            L"Game", MB_OK | MB_ICONERROR);
	}

	return result;
}
