#pragma once

/// <summary>
/// Gameパネルとショートカットから要求する再生操作
/// </summary>
enum class EditorPlayAction {
	NONE,
	PLAY,
	PLAY_STARTUP,
	RESTART,
	STOP,
	STOP_AND_SHOW_SOURCE_OBJECT,
	TOGGLE_PAUSE,
	STEP,
	RENDER_ERROR,
};
