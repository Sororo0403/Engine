#pragma once

#include "animation/AnimationClipComponent.h"
#include <string>
#include <vector>

class ImGuiSystem;
class Scene;

/// <summary>
/// Assetsから開いたクリップの編集と保存を管理する
/// </summary>
class AnimationClipEditor {
  public:
	enum class Result { NONE, SAVED, CANCELLED };

	void ShowCreate(const std::filesystem::path &directory);
	bool ShowEdit(const std::filesystem::path &path, const Scene &editingScene,
	              std::string &error);
	Result Draw(const ImGuiSystem &ui);
	const std::filesystem::path &GetSavedPath() const { return path_; }

  private:
	Result SaveClip();

	static void DrawKeys(AnimationClipComponent &clip, float &playhead);

	AnimationClipComponent clip_, original_;
	std::filesystem::path path_, directory_;
	std::vector<float> markerTimes_;
	std::string name_, error_;
	float playhead_ = 0;
	bool openRequested_ = false;
};
