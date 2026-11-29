#pragma once

#include "gameplay/CharacterInputReader.h"
#include "gameplay/OrbitCameraInputReader.h"

/// 試遊・配布版がシミュレーションへ渡す移動とカメラ操作。
struct SceneControls {
	CharacterInput character;
	OrbitCameraInput orbit;

	/// フォーカスや表示範囲の判定後に、許可されたデバイスから読み取る。
	static SceneControls Read(const Keyboard &keyboard, const Mouse *mouse,
	                          const Gamepad *gamepad, const GameInputBindings &bindings,
	                          const CameraPose &camera, bool cameraRelativeMovement,
	                          const CharacterSettings *characterSettings) {
		return {
		    CharacterInputReader::Read(keyboard, bindings,
		                               cameraRelativeMovement ? &camera : nullptr,
		                               gamepad, characterSettings),
		    OrbitCameraInputReader::Read(mouse, gamepad, bindings.camera),
		};
	}
};
