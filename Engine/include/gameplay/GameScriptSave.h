#pragma once

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

struct GameConfig;

/// Lua の共有データのうち、保存対象の変更だけをディスクへ反映する。
class GameScriptSave {
  public:
	using Clock = std::chrono::steady_clock;

	void Load(const GameConfig &config, bool editorTest);
	std::string_view GetSavedData() const { return savedData_; }
	void Update(const GameConfig &config, std::string_view current,
	            Clock::time_point now = Clock::now());

  private:
	std::filesystem::path path_;
	std::string observedData_;
	std::string savedData_ = "{}";
	Clock::time_point nextWrite_{};
};
