#include "gameplay/GameScriptSave.h"

#include "core/Logger.h"
#include "gameplay/GameConfig.h"
#include "platform/windows/PathUtils.h"
#include <utility>

void GameScriptSave::Load(const GameConfig &config, GameScriptSaveLocation location) {
	// 読み込む保存先が変わっても、前回のデータや再試行待ちを持ち越さない。
	savedSettings_ = "{}";
	lastProcessedSharedData_.clear();
	retryAfter_ = {};
	path_.clear();

	std::filesystem::path candidatePath;
	std::string error;
	if (config.LoadStartupScriptSettings(location, candidatePath, savedSettings_, error)) {
		path_ = std::move(candidatePath);
		return;
	}

	// 読めなかったファイルには書き込まず、診断にだけ保存先を使う。
	if (candidatePath.empty()) {
		Logger::Warning(error);
	} else {
		Logger::Warning(error + " Game progress will not be saved during this run.",
		                candidatePath);
	}
}

void GameScriptSave::Update(const GameConfig &config, std::string_view sharedData,
                            Clock::time_point now) {
	if (path_.empty() || sharedData == lastProcessedSharedData_ || now < retryAfter_)
		return;

	auto settings = config.SelectScriptSettings(sharedData);
	if (!settings) {
		lastProcessedSharedData_ = sharedData;
		Logger::Warning("Could not save game script settings: shared data must be a JSON object.",
		                path_);
		return;
	}
	if (*settings != savedSettings_) {
		std::string error;
		if (!GameConfig::SaveScriptSettings(path_, *settings, error)) {
			retryAfter_ = now + std::chrono::seconds(1);
			Logger::Warning("Could not save game script settings: " +
			                PathUtils::ToUtf8(path_) + "\n" + error, path_);
			return;
		}
		savedSettings_ = std::move(*settings);
	}
	// 書き込みが不要な場合も確認済みとし、次のフレームでの再比較を省く。
	lastProcessedSharedData_ = sharedData;
	retryAfter_ = {};
}
