#include "gameplay/GameScriptSave.h"

#include "core/Logger.h"
#include "gameplay/GameConfig.h"
#include "platform/windows/PathUtils.h"
#include <utility>

void GameScriptSave::Load(const GameConfig &config, GameScriptSaveLocation location) {
	// 読み込む保存先が変わっても、前回のデータや再試行待ちを持ち越さない。
	savedData_ = "{}";
	lastProcessedData_.clear();
	retryAfter_ = {};

	std::string error;
	if (config.LoadStartupScriptSettings(location, path_, savedData_, error))
		return;

	// 診断を出す前に保存を無効化し、読めなかったファイルを保護する。
	const auto failedPath = std::exchange(path_, {});
	if (failedPath.empty()) {
		Logger::Warning(error);
	} else {
		Logger::Warning(error + " Game progress will not be saved during this run.",
		                failedPath);
	}
}

void GameScriptSave::Update(const GameConfig &config, std::string_view current,
                            Clock::time_point now) {
	if (path_.empty() || current == lastProcessedData_ || now < retryAfter_)
		return;

	auto settings = config.SelectScriptSettings(current);
	if (!settings) {
		lastProcessedData_ = current;
		Logger::Warning("Could not save game script settings: shared data must be a JSON object.",
		                path_);
		return;
	}
	if (*settings != savedData_) {
		std::string error;
		if (!GameConfig::SaveScriptSettings(path_, *settings, error)) {
			retryAfter_ = now + std::chrono::seconds(1);
			Logger::Warning("Could not save game script settings: " +
			                PathUtils::ToUtf8(path_) + "\n" + error, path_);
			return;
		}
		savedData_ = std::move(*settings);
	}
	// 書き込みが不要な場合も確認済みとし、次のフレームでの再比較を省く。
	lastProcessedData_ = current;
	retryAfter_ = {};
}
