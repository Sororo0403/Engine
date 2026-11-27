#include "dialogs/GameSettingsDialog.h"

#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"

#include <algorithm>
#include <exception>
#include <format>
#include <imgui.h>
#include <utility>

void GameSettingsDialog::Show(const GameConfig &config,
                              const std::filesystem::path &directory) {
	config_ = config;
	title_ = config.title;
	width_ = config.width;
	height_ = config.height;
	input_ = config.input;
	actions_ = config.actions;
	cameraRelativeMovement_ = config.cameraRelativeMovement;
	gamepadEnabled_ = config.gamepadEnabled;
	fullscreen_ = config.fullscreen;
	verticalSync_ = config.verticalSync;
	frameTimeLimit_ = config.frameTimeLimit;
	rigidBodyGravity_ = config.rigidBodyGravity;
	lighting_ = config.lighting;
	settingsId_ = config.settingsId;
	persistentScriptKeys_ = config.persistentScriptKeys;
	error_.clear();
	source_.clear();
	lastSavedPath_.clear();
	destination_ = directory / L"Game.settings.json";
	saving_ = false;
	opening_ = true;
	selecting_ = false;
}

void GameSettingsDialog::Reopen(std::string error) {
	error_ = std::move(error);
	opening_ = true;
}

GameSettingsResult GameSettingsDialog::Draw(const ImGuiSystem &ui) {
	constexpr const char *title = "Game Settings###GameSettingsDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({560, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return GameSettingsResult::NONE;
	}

	ui.BeginDisabled(selecting_);

	if (ui.Button("Load Game Configuration")) {
		saving_ = false;
		picker_.Show(FileDialogMode::OPEN, source_,
		             FileDialogFilter::GAME_CONFIG);
		selecting_ = true;
	}

	ui.SameLine();
	const bool saveConfiguration = ui.Button("Save Game Configuration");

	ImGui::BeginChild(
	    "GameSettingsFields",
	    {0, (std::max)(120.0f,
	                   (std::min)(550.0f, ImGui::GetMainViewport()->WorkSize.y -
	                                          200.0f))});
	ImGui::SeparatorText("Game");
	ui.InputText("Game Title", title_);
	ImGui::InputInt("Width", &width_);
	ImGui::InputInt("Height", &height_);
	ImGui::Checkbox("Borderless Fullscreen", &fullscreen_);
	ImGui::Checkbox("Vertical Sync", &verticalSync_);
	ImGui::DragFloat3("Rigid Body Gravity", rigidBodyGravity_.data(), .1f, -1000.f, 1000.f,
	                  "%.2f", ImGuiSliderFlags_AlwaysClamp);
	bool limitFrameTime = frameTimeLimit_ > 0.0f;
	if (ImGui::Checkbox("Limit Simulation Frame Time", &limitFrameTime))
		frameTimeLimit_ = limitFrameTime ? GameConfig::kMaximumFrameTimeLimit : 0.0f;
	if (limitFrameTime) {
		constexpr float millisecondsPerSecond = 1000.0f;
		float milliseconds = frameTimeLimit_ * millisecondsPerSecond;
		if (ImGui::SliderFloat("Maximum Frame Time (ms)", &milliseconds,
		                       GameConfig::kMinimumFrameTimeLimit * millisecondsPerSecond,
		                       GameConfig::kMaximumFrameTimeLimit * millisecondsPerSecond,
		                       "%.1f", ImGuiSliderFlags_AlwaysClamp))
			frameTimeLimit_ = milliseconds / millisecondsPerSecond;
	}

	ImGui::Checkbox("Camera Relative Movement", &cameraRelativeMovement_);

	ImGui::SeparatorText("Lighting");
	ImGui::SliderFloat("Default Ambient Light", &lighting_.ambient, 0.0f, 1.0f,
	                   "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SeparatorText("Gameplay Input");
	ImGui::Checkbox("Enable Gamepad", &gamepadEnabled_);
	ImGui::Checkbox("Also Move with Arrow Keys", &input_.arrowMovement);
	const std::array<const char *, GameInputBindings::kActions.size()> labels{
	    "Move Forward", "Move Backward", "Move Left",
	    "Move Right",   "Jump",          "Interact"};

	for (std::size_t i = 0; i < GameInputBindings::kActions.size(); ++i) {
		auto &key = input_.*GameInputBindings::kActions[i].member;

		if (ImGui::BeginCombo(labels[i],
		                      GameInputBindings::GetName(key).data())) {
			for (const auto &option : GameInputBindings::kOptions) {
				if (ui.Selectable(option.name.data(), key == option.key)) {
					key = option.key;
				}
			}

			ImGui::EndCombo();
		}
	}

	const auto drawButtonCombo = [&](const char *label, auto &selected,
	                         const auto &options) {
		const char *preview = "None";

		for (const auto &option : options) {
			if (selected == option.button)
				preview = option.name;
		}

		if (ImGui::BeginCombo(label, preview)) {
			if (ui.Selectable("None", !selected))
				selected.reset();
			for (const auto &option : options) {
				if (ui.Selectable(option.name,
				                  selected == option.button))
					selected = option.button;
			}

			ImGui::EndCombo();
		}
	};
	const auto drawStickCombo = [](const char *label, GameInputBindings::MoveStick &stick) {
		int selection = static_cast<int>(stick);
		if (ImGui::Combo(label, &selection, "None\0Left Stick\0Right Stick\0"))
			stick = static_cast<GameInputBindings::MoveStick>(selection);
	};
	if (gamepadEnabled_ && ImGui::TreeNode("Gamepad Bindings")) {
		drawStickCombo("Gamepad Move Stick", input_.moveStick);
		ImGui::Checkbox("Also Move with D-Pad", &input_.dpadMovement);
		drawButtonCombo("Gamepad Jump", input_.gamepadJump, GameActionBinding::kGamepadOptions);
		drawButtonCombo("Gamepad Interact", input_.gamepadInteract, GameActionBinding::kGamepadOptions);
		ImGui::TreePop();
	}
	const bool invalidAxisThresholds = !input_.HasValidAxisThresholds();
	if ((gamepadEnabled_ || invalidAxisThresholds) && ui.CollapsingHeader("Gamepad Sensitivity")) {
		if (gamepadEnabled_) {
			ImGui::SliderFloat("Left Stick Dead Zone", &input_.leftStickDeadZone, 0, .99f);
			ImGui::SliderFloat("Right Stick Dead Zone", &input_.rightStickDeadZone, 0, .99f);
		}
		if (invalidAxisThresholds || std::ranges::any_of(actions_, [](const auto &action) {
			    return action.gamepadAxis.has_value();
		    })) {
			ImGui::SliderFloat("Axis Press Threshold", &input_.axisPressThreshold, .01f, 1);
			ImGui::SliderFloat("Axis Release Threshold", &input_.axisReleaseThreshold, 0, .99f);
		}
	}
	if (ImGui::CollapsingHeader("Camera Input")) {
		if (gamepadEnabled_) {
			drawStickCombo("Orbit Stick", input_.camera.stick);
			drawButtonCombo("Gamepad Camera Reset", input_.camera.padReset, GameActionBinding::kGamepadOptions);
		}
		ImGui::Checkbox("Mouse Wheel Zoom", &input_.camera.wheelZoom);
		drawButtonCombo("Orbit Drag", input_.camera.rotate, GameActionBinding::kMouseOptions);
		drawButtonCombo("Mouse Camera Reset", input_.camera.mouseReset, GameActionBinding::kMouseOptions);
	}
	const auto drawKeyCombo = [&](const char *label, std::optional<Key> &value) {
		if (ImGui::BeginCombo(label, value ? GameActionBinding::GetKeyName(*value).data() : "None")) {
			if (ui.Selectable("None", !value))
				value.reset();
			for (const auto &option : GameInputBindings::kOptions)
				if (ui.Selectable(option.name.data(), value == option.key))
					value = option.key;
			for (const auto &option : GameActionBinding::kAdditionalKeyboardOptions)
				if (ui.Selectable(option.name.data(), value == option.key))
					value = option.key;
			ImGui::EndCombo();
		}
	};
	if (ImGui::CollapsingHeader("Game UI Input")) {
		constexpr std::array uiLabels{"Left", "Right", "Up", "Down", "Submit"};
		for (std::size_t i = 0; i < uiLabels.size(); ++i) {
			const auto keyLabel = std::string("UI Key ") + uiLabels[i];
			drawKeyCombo(keyLabel.c_str(), input_.ui.keys[i]);
		}
		drawKeyCombo("UI Cycle Focus", input_.ui.next);
		if (input_.ui.next) {
			using Modifier = GameInputBindings::UI::ReverseModifier;
			constexpr std::array modifiers{"None", "Shift", "Ctrl", "Alt"};
			ImGui::OpenPopupOnItemClick("UIReverseFocus");
			ImGui::SetItemTooltip("Right-click to choose the reverse focus modifier.");
			if (ImGui::BeginPopup("UIReverseFocus")) {
				ImGui::TextDisabled("UI Reverse Focus Modifier");
				for (std::size_t i = 0; i < modifiers.size(); ++i) {
					const auto modifier = static_cast<Modifier>(i);
					if (ImGui::MenuItem(modifiers[i], nullptr, input_.ui.reverseModifier == modifier))
						input_.ui.reverseModifier = modifier;
				}
				ImGui::EndPopup();
			}
		}
		drawKeyCombo("UI Alternate Submit", input_.ui.alternateSubmit);
		drawButtonCombo("UI Pointer Button", input_.ui.pointer, GameActionBinding::kMouseOptions);
		ImGui::Checkbox("UI Captures Gameplay Input", &input_.ui.capturesGameplay);
		if (gamepadEnabled_ && ImGui::TreeNode("UI Gamepad Bindings")) {
			for (std::size_t i = 0; i < uiLabels.size(); ++i) {
				drawButtonCombo(uiLabels[i], input_.ui.buttons[i],
				                GameActionBinding::kGamepadOptions);
			}
			ImGui::TreePop();
		}
	}
	ImGui::SeparatorText("Named Input Actions");

	const bool showActions = !actions_.empty();
	if (showActions && ImGui::BeginChild("NamedActions", {0, 200}, ImGuiChildFlags_Borders)) {
		for (std::size_t i = 0; i < actions_.size();) {
			ImGui::PushID(static_cast<int>(i));
			auto &action = actions_[i];
			ui.InputText("Name", action.name);
			ImGui::SetItemTooltip("Right-click to remove this action.");
			bool remove = false;
			if (ImGui::BeginPopupContextItem("NamedActionOptions")) {
				remove = ui.MenuItem("Remove Action");
				ImGui::EndPopup();
			}
			if (remove) {
				ImGui::PopID();
				actions_.erase(actions_.begin() + static_cast<std::ptrdiff_t>(i));
				continue;
			}
			drawKeyCombo("Keyboard", action.keyboard);
			drawButtonCombo("Mouse", action.mouse, GameActionBinding::kMouseOptions);
			if (gamepadEnabled_) {
				drawButtonCombo("Gamepad", action.gamepad,
				        GameActionBinding::kGamepadOptions);
				drawButtonCombo("Gamepad Axis", action.gamepadAxis,
				        GameActionBinding::kGamepadAxisOptions);
			}
			if (i + 1 < actions_.size())
				ImGui::Separator();
			ImGui::PopID();
			++i;
		}
	}

	if (showActions)
		ImGui::EndChild();
	if (actions_.size() >= GameActionBinding::kMaximumCount) {
		ImGui::TextDisabled("Maximum of %zu named actions reached.",
		                    GameActionBinding::kMaximumCount);
	} else if (ui.Button("Add Action")) {
		for (std::size_t suffix = 1;; ++suffix) {
			const auto name = "action" + std::to_string(suffix);

			if (std::none_of(actions_.begin(), actions_.end(),
			                 [&](const auto &a) { return a.name == name; })) {
				actions_.push_back({name});
				break;
			}
		}
	}

	ImGui::EndChild();
	ui.EndDisabled();

	if (saveConfiguration) {
		if (BuildConfiguration(pendingSave_)) {
			picker_.Show(FileDialogMode::SAVE,
			             destination_.empty()
			                 ? std::filesystem::path(L"Game.settings.json")
			                 : destination_,
			             FileDialogFilter::GAME_CONFIG);
			selecting_ = true;
			saving_ = true;
		}
	}

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	GameSettingsResult result = GameSettingsResult::NONE;

	ui.BeginDisabled(selecting_);
	const auto hasKey = [](const auto &keys, const auto &key) {
		return std::ranges::find(keys, key) != keys.end();
	};
	const auto removed = [&](const auto &key) { return !hasKey(persistentScriptKeys_, key); };
	const auto added = [&](const auto &key) { return !hasKey(config_.persistentScriptKeys, key); };
	const bool keysChanged = std::ranges::any_of(config_.persistentScriptKeys, removed) ||
	                         std::ranges::any_of(persistentScriptKeys_, added);
	if (settingsId_ != config_.settingsId || keysChanged) {
		ImGui::TextWrapped("The loaded configuration changes the script save settings.");
		if (settingsId_ != config_.settingsId) {
			ImGui::TextWrapped("Save data ID: %s -> %s",
			                   config_.settingsId.empty() ? "Disabled" : config_.settingsId.c_str(),
			                   settingsId_.empty() ? "Disabled" : settingsId_.c_str());
		}
		if (keysChanged && ui.CollapsingHeader("Saved Script Variables")) {
			if (ui.BeginChild("ScriptSaveChanges", 0.f, ImGui::GetTextLineHeightWithSpacing() * 4)) {
				for (const auto &key : config_.persistentScriptKeys) {
					if (removed(key)) {
						ImGui::BulletText("Remove from save: %s", key.c_str());
					}
				}
				for (const auto &key : persistentScriptKeys_) {
					if (added(key)) {
						ImGui::BulletText("Add to save: %s", key.c_str());
					}
				}
			}
			ui.EndChild();
		}
		if (ui.Button("Keep Current Script Save Settings")) {
			settingsId_ = config_.settingsId;
			persistentScriptKeys_ = config_.persistentScriptKeys;
		}
	}
	const bool apply = ui.Button("Apply");
	ui.SameLine();
	const bool cancel =
	    ui.Button("Cancel") ||
	    (!selecting_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
	ui.EndDisabled();

	if (cancel) {
		result = GameSettingsResult::CANCELLED;
	} else if (apply) {
		GameConfig candidate;

		if (BuildConfiguration(candidate)) {
			config_ = std::move(candidate);
			result = GameSettingsResult::ACCEPTED;
		}
	}

	ImGui::SetItemDefaultFocus();

	if (selecting_) {
		const auto selected = picker_.Draw(ui);
		selecting_ = selected == FileDialogResult::NONE;

		if (selected == FileDialogResult::ACCEPTED) {
			const auto path = picker_.GetSelectedPath();
			if (saving_) {
				destination_ = path;
				selecting_ = !pendingSave_.Save(destination_, error_, picker_.IsOverwriteConfirmed());
				if (!selecting_)
					lastSavedPath_ = destination_;
			} else {
				selecting_ = !LoadConfiguration(path);
				if (!selecting_)
					source_ = path;
			}

			if (selecting_) {
				picker_.RetrySelection(std::move(error_), path);
				error_.clear();
			}
		}
	}

	if (result != GameSettingsResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

bool GameSettingsDialog::LoadConfiguration(const std::filesystem::path &path) {
	GameConfig loaded;

	if (!loaded.Load(path, error_)) {
		return false;
	}

	title_ = loaded.title;
	width_ = loaded.width;
	height_ = loaded.height;
	input_ = loaded.input;
	actions_ = loaded.actions;
	cameraRelativeMovement_ = loaded.cameraRelativeMovement;
	gamepadEnabled_ = loaded.gamepadEnabled;
	fullscreen_ = loaded.fullscreen;
	verticalSync_ = loaded.verticalSync;
	frameTimeLimit_ = loaded.frameTimeLimit;
	rigidBodyGravity_ = loaded.rigidBodyGravity;
	lighting_ = loaded.lighting;
	settingsId_ = std::move(loaded.settingsId);
	persistentScriptKeys_ = std::move(loaded.persistentScriptKeys);
	return true;
}

bool GameSettingsDialog::BuildConfiguration(GameConfig &candidate) {
	auto value = config_;
	value.title = title_;
	value.width = width_;
	value.height = height_;
	value.input = input_;
	value.actions = actions_;
	value.cameraRelativeMovement = cameraRelativeMovement_;
	value.gamepadEnabled = gamepadEnabled_;
	value.fullscreen = fullscreen_;
	value.verticalSync = verticalSync_;
	value.frameTimeLimit = frameTimeLimit_;
	value.rigidBodyGravity = rigidBodyGravity_;
	value.lighting = lighting_;
	value.settingsId = settingsId_;
	value.persistentScriptKeys = persistentScriptKeys_;

	if (!value.IsValid()) {
		error_ =
		    !GameActionBinding::IsValid(value.actions)
		        ? "Use unique action names (1-64 UTF-8 bytes) and supported "
		          "bindings (up to 32 actions)."
		    : !value.input.HasValidAxisThresholds()
		        ? "In Gamepad Sensitivity, set the axis release threshold below "
		          "the press threshold. Both must be between 0 and 1."
		    : !value.input.IsValid()
		        ? "Choose different supported keys for every gameplay action."
		    : !value.lighting.IsValid()
		        ? "Ambient light must be between 0 and 1, and the saved legacy "
		          "lighting settings must be valid."
		        : std::format("Enter a title and a valid window size ({}-{}).",
		                      GameConfig::kMinimumWindowDimension,
		                      GameConfig::kMaximumWindowDimension);
		return false;
	}

	candidate = std::move(value);
	error_.clear();
	return true;
}
