#pragma once

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

struct GameConfig;
enum class GameScriptSaveLocation;

/// Lua の共有データのうち、保存対象の変更だけをディスクへ反映する。
class GameScriptSave {
  public:
	using Clock = std::chrono::steady_clock;

	void Load(const GameConfig &config, GameScriptSaveLocation location);
	std::string_view GetSavedData() const { return savedSettings_; }
	void Update(const GameConfig &config, std::string_view sharedData,
	            Clock::time_point now = Clock::now());

  private:
	std::filesystem::path path_;
	// 共有データ全体から、保存対象の値だけを抽出する。
	std::string lastProcessedSharedData_;
	std::string savedSettings_ = "{}";
	Clock::time_point retryAfter_{};
};
