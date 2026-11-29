#include "gameplay/GameScriptSave.h"

#include "core/Logger.h"
#include "gameplay/GameConfig.h"
#include "platform/windows/PathUtils.h"
#include <utility>

void GameScriptSave::Load(const GameConfig &config, GameScriptSaveLocation location) {
	std::string error;
	if (config.LoadStartupScriptSettings(location, path_, savedData_, error))
		return;

	if (path_.empty()) {
		Logger::Warning("Game script settings directory is unavailable.");
	} else {
		// 読めなかったセーブを初期値で上書きしない。
		Logger::Warning(error + " Game progress will not be saved during this run.", path_);
		path_.clear();
	}
}

void GameScriptSave::Update(const GameConfig &config, std::string_view current,
                            Clock::time_point now) {
	if (path_.empty() || current == observedData_ || now < nextWrite_)
		return;

	auto settings = config.SelectScriptSettings(current);
	if (settings != savedData_) {
		std::string error;
		if (!GameConfig::SaveScriptSettings(path_, settings, error)) {
			Logger::Warning("Could not save game script settings: " +
			                PathUtils::ToUtf8(path_) + "\n" + error, path_);
			nextWrite_ = now + std::chrono::seconds(1);
			return;
		}
		savedData_ = std::move(settings);
	}
	// 保存済みの値に戻った場合も、再試行の待ち時間を解除する。
	observedData_ = current;
	nextWrite_ = {};
}
