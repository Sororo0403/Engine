#pragma once

class ModelManager;
class RenderSystem;
class InputSystem;
class ImGuiSystem;
class AudioClipManager;
class AudioSystem;

/// <summary>
/// アプリ側が使用できるエンジンの共通機能への参照
/// </summary>
struct EngineContext {
	EngineContext(ModelManager &models, RenderSystem &render, const InputSystem &input,
	              ImGuiSystem &ui, AudioClipManager &audioClips, AudioSystem &audio)
	    : models(models), render(render), input(input), ui(ui), audioClips(audioClips),
	      audio(audio) {}

	ModelManager &models;
	RenderSystem &render;
	const InputSystem &input;
	ImGuiSystem &ui;
	AudioClipManager &audioClips;
	AudioSystem &audio;
};
