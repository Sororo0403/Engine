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
	draft_ = config;
	error_.clear();
	source_.clear();
	destination_ = directory / L"Game.settings.json";
	opening_ = true;
	fileSelection_ = FileSelection::NONE;
}

void GameSettingsDialog::Reopen(std::string error) {
	error_ = std::move(error);
	opening_ = true;
}

namespace {
template <class Selected, class Options>
void DrawButtonCombo(const ImGuiSystem &ui, const char *label, Selected &selected,
                     const Options &options) {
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
}

void DrawStickCombo(const char *label, GameInputBindings::MoveStick &stick) {
	int selection = static_cast<int>(stick);
	if (ImGui::Combo(label, &selection, "None\0Left Stick\0Right Stick\0"))
		stick = static_cast<GameInputBindings::MoveStick>(selection);
}

void DrawKeyCombo(const ImGuiSystem &ui, const char *label, std::optional<Key> &value) {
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
}
} // namespace

void GameSettingsDialog::DrawGameFields(const ImGuiSystem &ui) {
	ImGui::SeparatorText("Game");
	ui.InputText("Game Title", draft_.title);
	ImGui::InputInt("Width", &draft_.width);
	ImGui::InputInt("Height", &draft_.height);
	ImGui::Checkbox("Borderless Fullscreen", &draft_.fullscreen);
	ImGui::Checkbox("Vertical Sync", &draft_.verticalSync);
	ImGui::DragFloat3("Rigid Body Gravity", draft_.rigidBodyGravity.data(), .1f, -1000.f, 1000.f,
	                  "%.2f", ImGuiSliderFlags_AlwaysClamp);
	bool limitFrameTime = draft_.frameTimeLimit > 0.0f;
	if (ImGui::Checkbox("Limit Simulation Frame Time", &limitFrameTime))
		draft_.frameTimeLimit = limitFrameTime ? GameConfig::kMaximumFrameTimeLimit : 0.0f;
	if (limitFrameTime) {
		constexpr float millisecondsPerSecond = 1000.0f;
		float milliseconds = draft_.frameTimeLimit * millisecondsPerSecond;
		if (ImGui::SliderFloat("Maximum Frame Time (ms)", &milliseconds,
		                       GameConfig::kMinimumFrameTimeLimit * millisecondsPerSecond,
		                       GameConfig::kMaximumFrameTimeLimit * millisecondsPerSecond,
		                       "%.1f", ImGuiSliderFlags_AlwaysClamp))
			draft_.frameTimeLimit = milliseconds / millisecondsPerSecond;
	}

	ImGui::Checkbox("Camera Relative Movement", &draft_.cameraRelativeMovement);

	ImGui::SliderFloat("Default Ambient Light", &draft_.lighting.ambient, 0.0f, 1.0f,
	                   "%.2f", ImGuiSliderFlags_AlwaysClamp);
}

void GameSettingsDialog::DrawGameplayKeys(const ImGuiSystem &ui) {
	ImGui::SeparatorText("Gameplay Input");
	ImGui::Checkbox("Enable Gamepad", &draft_.gamepadEnabled);
	ImGui::Checkbox("Also Move with Arrow Keys", &draft_.input.arrowMovement);
	const std::array<const char *, GameInputBindings::kActions.size()> labels{
	    "Move Forward", "Move Backward", "Move Left",
	    "Move Right",   "Jump",          "Interact"};

	for (std::size_t i = 0; i < GameInputBindings::kActions.size(); ++i) {
		auto &key = draft_.input.*GameInputBindings::kActions[i].member;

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
}

void GameSettingsDialog::DrawGamepadFields(const ImGuiSystem &ui) {
	if (draft_.gamepadEnabled && ImGui::TreeNode("Gamepad Bindings")) {
		DrawStickCombo("Gamepad Move Stick", draft_.input.moveStick);
		ImGui::Checkbox("Also Move with D-Pad", &draft_.input.dpadMovement);
		DrawButtonCombo(ui, "Gamepad Jump", draft_.input.gamepadJump, GameActionBinding::kGamepadOptions);
		DrawButtonCombo(ui, "Gamepad Interact", draft_.input.gamepadInteract, GameActionBinding::kGamepadOptions);
		ImGui::TreePop();
	}
	const bool invalidAxisThresholds = !draft_.input.HasValidAxisThresholds();
	if ((draft_.gamepadEnabled || invalidAxisThresholds) && ui.CollapsingHeader("Gamepad Sensitivity")) {
		if (draft_.gamepadEnabled) {
			ImGui::SliderFloat("Left Stick Dead Zone", &draft_.input.leftStickDeadZone, 0, .99f);
			ImGui::SliderFloat("Right Stick Dead Zone", &draft_.input.rightStickDeadZone, 0, .99f);
		}
		if (invalidAxisThresholds || std::ranges::any_of(draft_.actions, [](const auto &action) {
			    return action.gamepadAxis.has_value();
		    })) {
			ImGui::SliderFloat("Axis Press Threshold", &draft_.input.axisPressThreshold, .01f, 1);
			ImGui::SliderFloat("Axis Release Threshold", &draft_.input.axisReleaseThreshold, 0, .99f);
		}
	}
}

void GameSettingsDialog::DrawCameraInput(const ImGuiSystem &ui) {
	if (ImGui::CollapsingHeader("Camera Input")) {
		if (draft_.gamepadEnabled) {
			DrawStickCombo("Orbit Stick", draft_.input.camera.stick);
			DrawButtonCombo(ui, "Gamepad Camera Reset", draft_.input.camera.padReset, GameActionBinding::kGamepadOptions);
		}
		ImGui::Checkbox("Mouse Wheel Zoom", &draft_.input.camera.wheelZoom);
		DrawButtonCombo(ui, "Orbit Drag", draft_.input.camera.rotate, GameActionBinding::kMouseOptions);
		DrawButtonCombo(ui, "Mouse Camera Reset", draft_.input.camera.mouseReset, GameActionBinding::kMouseOptions);
	}
}

void GameSettingsDialog::DrawUIInput(const ImGuiSystem &ui) {
	if (ImGui::CollapsingHeader("Game UI Input")) {
		constexpr std::array uiLabels{"Left", "Right", "Up", "Down", "Submit"};
		for (std::size_t i = 0; i < uiLabels.size(); ++i) {
			const auto keyLabel = std::string("UI Key ") + uiLabels[i];
			DrawKeyCombo(ui, keyLabel.c_str(), draft_.input.ui.keys[i]);
		}
		DrawKeyCombo(ui, "UI Cycle Focus", draft_.input.ui.next);
		if (draft_.input.ui.next) {
			using Modifier = GameInputBindings::UI::ReverseModifier;
			constexpr auto &modifiers = GameInputBindings::UI::kReverseNames;
			ImGui::OpenPopupOnItemClick("UIReverseFocus");
			ImGui::SetItemTooltip("Right-click to choose the reverse focus modifier.");
			if (ImGui::BeginPopup("UIReverseFocus")) {
				ImGui::TextDisabled("UI Reverse Focus Modifier");
				for (std::size_t i = 0; i < modifiers.size(); ++i) {
					const auto modifier = static_cast<Modifier>(i);
					if (ImGui::MenuItem(modifiers[i].data(), nullptr, draft_.input.ui.reverseModifier == modifier))
						draft_.input.ui.reverseModifier = modifier;
				}
				ImGui::EndPopup();
			}
		}
		DrawKeyCombo(ui, "UI Alternate Submit", draft_.input.ui.alternateSubmit);
		DrawButtonCombo(ui, "UI Pointer Button", draft_.input.ui.pointer, GameActionBinding::kMouseOptions);
		ImGui::Checkbox("UI Captures Gameplay Input", &draft_.input.ui.capturesGameplay);
		if (draft_.gamepadEnabled && ImGui::TreeNode("UI Gamepad Bindings")) {
			for (std::size_t i = 0; i < uiLabels.size(); ++i) {
				DrawButtonCombo(ui, uiLabels[i], draft_.input.ui.buttons[i],
				                GameActionBinding::kGamepadOptions);
			}
			ImGui::TreePop();
		}
	}
}

void GameSettingsDialog::DrawNamedActions(const ImGuiSystem &ui) {
	ImGui::SeparatorText("Named Input Actions");

	const bool showActions = !draft_.actions.empty();
	if (showActions && ImGui::BeginChild("NamedActions", {0, 200}, ImGuiChildFlags_Borders)) {
		for (std::size_t i = 0; i < draft_.actions.size();) {
			ImGui::PushID(static_cast<int>(i));
			auto &action = draft_.actions[i];
			ui.InputText("Name", action.name);
			ImGui::SetItemTooltip("Right-click to remove this action.");
			bool remove = false;
			if (ImGui::BeginPopupContextItem("NamedActionOptions")) {
				remove = ui.MenuItem("Remove Action");
				ImGui::EndPopup();
			}
			if (remove) {
				ImGui::PopID();
				draft_.actions.erase(draft_.actions.begin() + static_cast<std::ptrdiff_t>(i));
				continue;
			}
			DrawKeyCombo(ui, "Keyboard", action.keyboard);
			DrawButtonCombo(ui, "Mouse", action.mouse, GameActionBinding::kMouseOptions);
			if (draft_.gamepadEnabled) {
				DrawButtonCombo(ui, "Gamepad", action.gamepad,
				        GameActionBinding::kGamepadOptions);
				DrawButtonCombo(ui, "Gamepad Axis", action.gamepadAxis,
				        GameActionBinding::kGamepadAxisOptions);
			}
			if (i + 1 < draft_.actions.size())
				ImGui::Separator();
			ImGui::PopID();
			++i;
		}
	}

	if (showActions)
		ImGui::EndChild();
	if (draft_.actions.size() >= GameActionBinding::kMaximumCount) {
		ImGui::TextDisabled("Maximum of %zu named actions reached.",
		                    GameActionBinding::kMaximumCount);
	} else if (ui.Button("Add Action")) {
		for (std::size_t suffix = 1;; ++suffix) {
			const auto name = "action" + std::to_string(suffix);

			if (std::none_of(draft_.actions.begin(), draft_.actions.end(),
			                 [&](const auto &a) { return a.name == name; })) {
				draft_.actions.push_back({name});
				break;
			}
		}
	}
}

void GameSettingsDialog::DrawScriptSaveChanges(const ImGuiSystem &ui) {
	const auto hasKey = [](const auto &keys, const auto &key) {
		return std::ranges::find(keys, key) != keys.end();
	};
	const auto removed = [&](const auto &key) { return !hasKey(draft_.persistentScriptKeys, key); };
	const auto added = [&](const auto &key) { return !hasKey(config_.persistentScriptKeys, key); };
	const bool keysChanged =
	    std::ranges::any_of(config_.persistentScriptKeys, removed) ||
	    std::ranges::any_of(draft_.persistentScriptKeys, added);
	const bool saveIdChanged = draft_.settingsId != config_.settingsId;
	if (saveIdChanged || keysChanged) {
		ImGui::TextWrapped("The loaded configuration changes the script save settings.");
		if (saveIdChanged) {
			ImGui::TextWrapped("Save data ID: %s -> %s",
			                   config_.settingsId.empty() ? "Disabled" : config_.settingsId.c_str(),
			                   draft_.settingsId.empty() ? "Disabled" : draft_.settingsId.c_str());
		}
		if (keysChanged && ui.CollapsingHeader("Saved Script Variables")) {
			if (ui.BeginChild("ScriptSaveChanges", 0.f, ImGui::GetTextLineHeightWithSpacing() * 4)) {
				for (const auto &key : config_.persistentScriptKeys) {
					if (removed(key)) {
						ImGui::BulletText("Remove from save: %s", key.c_str());
					}
				}
				for (const auto &key : draft_.persistentScriptKeys) {
					if (added(key)) {
						ImGui::BulletText("Add to save: %s", key.c_str());
					}
				}
			}
			ui.EndChild();
		}
		if (ui.Button("Keep Current Script Save Settings")) {
			draft_.settingsId = config_.settingsId;
			draft_.persistentScriptKeys = config_.persistentScriptKeys;
		}
	}
}

void GameSettingsDialog::UpdateConfigurationPicker(const ImGuiSystem &ui) {
	if (fileSelection_ != FileSelection::NONE) {
		const auto selected = picker_.Draw(ui);
		if (selected == FileDialogResult::CANCELLED) {
			fileSelection_ = FileSelection::NONE;
		} else if (selected == FileDialogResult::ACCEPTED) {
			const auto path = picker_.GetSelectedPath();
			bool success;
			if (fileSelection_ == FileSelection::SAVE) {
				destination_ = path;
				success = draft_.Save(destination_, error_, picker_.IsOverwriteConfirmed());
			} else {
				success = LoadConfiguration(path);
				if (success)
					source_ = path;
			}

			if (success) {
				fileSelection_ = FileSelection::NONE;
			} else {
				picker_.RetrySelection(std::move(error_), path);
				error_.clear();
			}
		}
	}
}

bool GameSettingsDialog::DrawConfigurationMenu(const ImGuiSystem &ui) {
	bool saveConfiguration = false;
	if (ui.Button("Configuration File"))
		ImGui::OpenPopup("GameConfigurationFile");
	if (ImGui::BeginPopup("GameConfigurationFile")) {
		if (ui.MenuItem("Load Game Configuration")) {
			picker_.Show(FileDialogMode::OPEN, source_,
			             FileDialogFilter::GAME_CONFIG);
			fileSelection_ = FileSelection::LOAD;
		}
		saveConfiguration = ui.MenuItem("Save Game Configuration");
		ImGui::EndPopup();
	}
	return saveConfiguration;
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

	ui.BeginDisabled(fileSelection_ != FileSelection::NONE);

	const bool saveConfiguration = DrawConfigurationMenu(ui);

	ImGui::BeginChild(
	    "GameSettingsFields",
	    {0, (std::max)(120.0f,
	                   (std::min)(550.0f, ImGui::GetMainViewport()->WorkSize.y -
	                                          200.0f))});
	DrawGameFields(ui);
	DrawGameplayKeys(ui);


	DrawGamepadFields(ui);
	DrawCameraInput(ui);
	DrawUIInput(ui);
	DrawNamedActions(ui);

	ImGui::EndChild();
	ui.EndDisabled();

	if (saveConfiguration) {
		if (ValidateDraft()) {
			picker_.Show(FileDialogMode::SAVE,
			             destination_.empty()
			                 ? std::filesystem::path(L"Game.settings.json")
			                 : destination_,
			             FileDialogFilter::GAME_CONFIG);
			fileSelection_ = FileSelection::SAVE;
		}
	}

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	GameSettingsResult result = GameSettingsResult::NONE;

	ui.BeginDisabled(fileSelection_ != FileSelection::NONE);
	DrawScriptSaveChanges(ui);
	const bool apply = ui.Button("Apply");
	ui.SameLine();
	const bool cancel =
	    ui.Button("Cancel") ||
	    (fileSelection_ == FileSelection::NONE && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
	ui.EndDisabled();

	if (cancel) {
		result = GameSettingsResult::CANCELLED;
	} else if (apply && ValidateDraft()) {
		config_ = draft_;
		result = GameSettingsResult::ACCEPTED;
	}

	ImGui::SetItemDefaultFocus();

	UpdateConfigurationPicker(ui);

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

	loaded.scenePath = draft_.scenePath;
	loaded.fallbackCamera = draft_.fallbackCamera;
	draft_ = std::move(loaded);
	return true;
}

bool GameSettingsDialog::ValidateDraft() {
	const auto &value = draft_;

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
		        ? "Ambient light must be between 0 and 1."
		        : std::format("Enter a title and a valid window size ({}-{}).",
		                      GameConfig::kMinimumWindowDimension,
		                      GameConfig::kMaximumWindowDimension);
		return false;
	}

	error_.clear();
	return true;
}
