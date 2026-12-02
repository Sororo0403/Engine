#include "gameplay/GameConfig.h"
#include "gameplay/GameConfigDocument.h"
#include "graphics/lighting/ShadowSettings.h"
#include <cmath>
#include "graphics/camera/Camera.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/StringConversion.h"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <json.hpp>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {
constexpr char kGameConfigFormat[] = "EngineGame";
constexpr std::array<std::string_view, 3> kStickNames{"None", "Left", "Right"};
constexpr std::size_t kMaxScriptSettingsBytes = 32768;

std::optional<Key> ReadOptionalKey(const nlohmann::json &value, const char *error) {
	if (value.is_null())
		return std::nullopt;
	const auto key = GameActionBinding::FromKeyName(value.get_ref<const std::string &>());
	if (!key)
		throw std::runtime_error(error);
	return key;
}

template <typename Option, std::size_t Size>
std::optional<decltype(Option::button)> ReadButton(
    const nlohmann::json &value, const std::array<Option, Size> &options,
    const char *error) {
	if (value.is_null())
		return std::nullopt;
	const auto option = std::ranges::find_if(options, [&](const auto &candidate) {
		return value == candidate.name;
	});
	if (option != options.end())
		return option->button;
	throw std::runtime_error(error);
}

template <class Choice>
Choice ReadIndexedChoice(const nlohmann::json &value, const auto &names,
                         const char *error) {
	const auto &name = value.get_ref<const std::string &>();
	const auto found = std::ranges::find(names, name);
	if (found == names.end())
		throw std::runtime_error(error);
	return static_cast<Choice>(found - names.begin());
}

/// <summary>
/// 設定に登録されたキーから、保存可能な単一の値だけを取り出す
/// </summary>
std::string SelectPersistentValues(const nlohmann::json &data,
                                 const std::vector<std::string> &keys) {
	auto settings = nlohmann::json::object();
	for (const auto &key : keys) {
		const auto value = data.find(key);
		if (value == data.end())
			continue;
		if (value->is_boolean() || value->is_number() ||
		    (value->is_string() &&
		     value->get_ref<const std::string &>().size() <= 256)) {
			settings[key] = *value;
		}
	}
	return settings.dump();
}

bool IsSettingsName(std::string_view name) {
	return !name.empty() && name.size() <= 64 &&
	       std::ranges::all_of(name, [](char c) {
		       return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		              (c >= '0' && c <= '9') || c == '-' || c == '_';
	       });
}

bool IsStartupScenePath(const std::filesystem::path &path) {
	return !path.empty() && !path.has_root_path() &&
	       path.native().find(L'\0') == std::wstring::npos &&
	       PathUtils::HasExtension(path, ".json") &&
	       std::ranges::none_of(path, [](const auto &part) {
		       return part == L".." || part.native().find(L':') != std::wstring::npos;
	       });
}

/// <summary>
/// JSONから有限な3成分の数値を読み込む
/// </summary>
/// <param name="value">数値の配列</param>
/// <returns>読み込んだ値。型が無効なら例外</returns>
DirectX::XMFLOAT3 ReadVector(const nlohmann::json &value) {
	if (!value.is_array() || value.size() != 3) {
		throw std::runtime_error("Camera vectors need three numbers.");
	}

	if (!std::ranges::all_of(value, [](const auto &component) {
		    return component.is_number();
	    }))
		throw std::runtime_error("Camera values must be numbers.");

	return {value[0].get<float>(), value[1].get<float>(),
	        value[2].get<float>()};
}
} // namespace

std::filesystem::path GameConfig::GetScriptSettingsPath(GameScriptSaveLocation location) const {
	if (!IsSettingsName(settingsId)) {
		return {};
	}

	wchar_t *localAppData = nullptr;
	const auto result = _wdupenv_s(&localAppData, nullptr, L"LOCALAPPDATA");
	const std::unique_ptr<wchar_t, decltype(&std::free)> directory(localAppData, &std::free);
	if (result != 0 || !directory) {
		return {};
	}

	const std::filesystem::path root(directory.get());
	if (!root.is_absolute()) {
		return {};
	}
	const auto folder = location == GameScriptSaveLocation::EDITOR_TEST
	                        ? L"EditorTestGameSettings" : L"GameSettings";
	return root / L"Engine" / folder /
	       ("game-" + settingsId + ".json");
}

bool GameConfig::LoadStartupScriptSettings(GameScriptSaveLocation location, std::filesystem::path &path,
                                           std::string &settings, std::string &error) const {
	path = GetScriptSettingsPath(location);
	if (path.empty()) {
		error = location == GameScriptSaveLocation::EDITOR_TEST
		            ? "The Editor test save location is unavailable."
		            : "Game script settings directory is unavailable.";
		return false;
	}
	return LoadScriptSettings(path, settings, error);
}

bool GameConfig::LoadScriptSettings(const std::filesystem::path &path, std::string &settings,
                                    std::string &error) const {
	error.clear();
	const auto fail = [&](std::string_view reason) {
		error = "Could not load game script settings: " + PathUtils::ToUtf8(path) +
		        "\n" + std::string(reason);
		return false;
	};

	std::ifstream file(path, std::ios::binary);
	if (!file) {
		std::error_code status;
		if (std::filesystem::symlink_status(path, status).type() == std::filesystem::file_type::not_found &&
		    (!status || status == std::errc::no_such_file_or_directory)) {
			settings = "{}";
			return true;
		}
		return fail("The file could not be opened.");
	}

	std::string bytes(kMaxScriptSettingsBytes + 1, '\0');
	file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	if (file.bad() || (!file && !file.eof())) {
		return fail("The file could not be read.");
	}
	if (file.gcount() > static_cast<std::streamsize>(kMaxScriptSettingsBytes)) {
		return fail("The file exceeds the size limit.");
	}
	bytes.resize(static_cast<std::size_t>(file.gcount()));
	auto selected = SelectScriptSettings(bytes);
	if (!selected) {
		return fail("The file must contain a valid JSON object.");
	}

	settings = std::move(*selected);
	return true;
}

bool GameConfig::SaveScriptSettings(const std::filesystem::path &path,
                                    std::string_view settings, std::string &error) {
	if (settings.size() > kMaxScriptSettingsBytes) {
		error = "The file exceeds the size limit.";
		return false;
	}
	std::error_code directoryError;
	std::filesystem::create_directories(path.parent_path(), directoryError);
	if (directoryError) {
		error = directoryError.message();
		return false;
	}
	return FileUtils::WriteTextAtomically(path, settings, error);
}

std::optional<std::string> GameConfig::SelectScriptSettings(std::string_view data) const {
	const auto parsed = nlohmann::json::parse(data, nullptr, false);
	if (!parsed.is_object())
		return std::nullopt;
	return SelectPersistentValues(parsed, persistentScriptKeys);
}

bool GameConfig::IsValid() const {
	return HasValidWindowTitle() && IsValidWindowDimension(width) &&
	       IsValidWindowDimension(height) && HasValidStartupSettings();
}

bool GameConfig::HasValidWindowTitle() const {
	return !title.empty() && title.find('\0') == std::string::npos &&
	       !StringConversion::Utf8ToWide(title).empty();
}

bool GameConfig::IsValidFrameTimeLimit(float limit) {
	return limit == 0.0f || (std::isfinite(limit) &&
	       limit >= kMinimumFrameTimeLimit && limit <= kMaximumFrameTimeLimit);
}

bool GameConfig::IsValidWindowDimension(int value) {
	return value >= kMinimumWindowDimension && value <= kMaximumWindowDimension;
}

bool GameConfig::HasValidInputSettings() const {
	return input.IsValid() && GameActionBinding::IsValid(actions);
}

bool GameConfig::HasValidStartupSettings() const {
	const bool validGravity = std::ranges::all_of(rigidBodyGravity, [](float value) {
		return std::isfinite(value) && std::abs(value) <= 1000.f;
	});
	const bool validSaveSettings =
	    settingsId.empty() == persistentScriptKeys.empty() &&
	    (settingsId.empty() || IsSettingsName(settingsId)) &&
	    persistentScriptKeys.size() <= 32 &&
	    std::ranges::all_of(persistentScriptKeys, IsSettingsName);
	return validGravity && lighting.IsValid() && HasValidInputSettings() &&
	       IsValidFrameTimeLimit(frameTimeLimit) && IsStartupScenePath(scenePath) &&
	       validSaveSettings && Camera::IsValidPose(fallbackCamera);
}

bool GameConfig::Serialize(std::string &text, std::string &error) const {
	try {
		nlohmann::json document;
		if (!GameConfigDocument::Write(*this, document, error))
			return false;
		auto serialized = document.dump(2);
		serialized += '\n';
		text.swap(serialized);
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

namespace {
nlohmann::json WriteOptionalButton(const auto &button, const auto &options) {
	if (!button)
		return nullptr;
	return options[static_cast<std::size_t>(*button)].name;
}
auto WriteGamepadButton(const auto &button) {
	return WriteOptionalButton(button, GameActionBinding::kGamepadOptions);
}
auto WriteMouseButton(const auto &button) {
	return WriteOptionalButton(button, GameActionBinding::kMouseOptions);
}
nlohmann::json WriteOptionalKey(std::optional<Key> key) {
	return key ? nlohmann::json(GameActionBinding::GetKeyName(*key)) : nlohmann::json(nullptr);
}

auto ReadInputGamepadButton(const nlohmann::json &value) {
	return ReadButton(value, GameActionBinding::kGamepadOptions,
	                  "Unsupported gameplay gamepad button.");
}

auto ReadInputMouseButton(const nlohmann::json &value) {
	return ReadButton(value, GameActionBinding::kMouseOptions,
	                  "Unsupported mouse button.");
}

nlohmann::json WriteCameraBindings(const GameInputBindings::Camera &camera) {
	return {
	    {"stick", kStickNames[static_cast<std::size_t>(camera.stick)]},
	    {"rotate", WriteMouseButton(camera.rotate)}, {"mouseReset", WriteMouseButton(camera.mouseReset)},
	    {"padReset", WriteGamepadButton(camera.padReset)}, {"wheelZoom", camera.wheelZoom}};
}

void ReadCameraBindings(GameInputBindings::Camera &camera, const nlohmann::json &settings) {
	camera.stick = ReadIndexedChoice<GameInputBindings::MoveStick>(
	    settings.at("stick"), kStickNames, "Unsupported camera stick.");
	camera.rotate = ReadInputMouseButton(settings.at("rotate"));
	camera.mouseReset = ReadInputMouseButton(settings.at("mouseReset"));
	camera.padReset = ReadInputGamepadButton(settings.at("padReset"));
	camera.wheelZoom = settings.at("wheelZoom").get<bool>();
}

nlohmann::json WriteUIBindings(const GameInputBindings::UI &ui) {
	auto uiKeys = nlohmann::json::array();
	auto uiButtons = nlohmann::json::array();
	for (std::size_t i = 0; i < GameInputBindings::UI::COUNT; ++i) {
		uiKeys.push_back(WriteOptionalKey(ui.keys[i]));
		uiButtons.push_back(WriteGamepadButton(ui.buttons[i]));
	}
	return {
	    {"keys", std::move(uiKeys)}, {"buttons", std::move(uiButtons)},
	    {"next", WriteOptionalKey(ui.next)}, {"alternateSubmit", WriteOptionalKey(ui.alternateSubmit)},
	    {"pointer", WriteMouseButton(ui.pointer)}, {"capturesGameplay", ui.capturesGameplay},
	    {"reverseModifier", GameInputBindings::UI::kReverseNames[static_cast<std::size_t>(ui.reverseModifier)]}};
}

void ReadUIBindings(GameInputBindings::UI &ui, const nlohmann::json &settings) {
	const auto &keys = settings.at("keys");
	const auto &buttons = settings.at("buttons");
	if (!keys.is_array() || !buttons.is_array() ||
	    keys.size() != GameInputBindings::UI::COUNT || buttons.size() != keys.size())
		throw std::runtime_error("Invalid UI bindings.");
	constexpr auto keyError = "Unsupported UI key.";
	for (std::size_t i = 0; i < keys.size(); ++i) {
		ui.keys[i] = ReadOptionalKey(keys[i], keyError);
		ui.buttons[i] = ReadInputGamepadButton(buttons[i]);
	}
	ui.next = ReadOptionalKey(settings.at("next"), keyError);
	ui.alternateSubmit = ReadOptionalKey(settings.at("alternateSubmit"), keyError);
	ui.pointer = ReadInputMouseButton(settings.at("pointer"));
	ui.capturesGameplay = settings.at("capturesGameplay").get<bool>();
	ui.reverseModifier = ReadIndexedChoice<GameInputBindings::UI::ReverseModifier>(
	    settings.at("reverseModifier"), GameInputBindings::UI::kReverseNames,
	    "Unsupported UI reverse focus modifier.");
}

nlohmann::json WriteInputBindings(const GameInputBindings &input) {
	nlohmann::json inputJson{{"arrowMovement", input.arrowMovement}};

	for (const auto &action : GameInputBindings::kActions) {
		inputJson[action.name] =
		    GameInputBindings::GetName(input.*action.member);
	}

	inputJson["moveStick"] = kStickNames[static_cast<std::size_t>(input.moveStick)];
	inputJson["dpadMovement"] = input.dpadMovement;
	inputJson["leftStickDeadZone"] = input.leftStickDeadZone;
	inputJson["rightStickDeadZone"] = input.rightStickDeadZone;
	inputJson["axisPressThreshold"] = input.axisPressThreshold;
	inputJson["axisReleaseThreshold"] = input.axisReleaseThreshold;
	inputJson["gamepadJump"] = WriteGamepadButton(input.gamepadJump);
	inputJson["gamepadInteract"] = WriteGamepadButton(input.gamepadInteract);

	inputJson["camera"] = WriteCameraBindings(input.camera);
	inputJson["ui"] = WriteUIBindings(input.ui);
	return inputJson;
}

void ReadInputBindings(GameInputBindings &input, const nlohmann::json &bindings) {
	input.arrowMovement = bindings.at("arrowMovement").get<bool>();

	for (const auto &action : GameInputBindings::kActions) {
		const auto key = GameInputBindings::FromName(
		    bindings.at(action.name).get<std::string>());

		if (!key) {
			throw std::runtime_error("Unsupported gameplay key.");
		}

		input.*action.member = *key;
	}

	input.leftStickDeadZone = bindings.at("leftStickDeadZone").get<float>();
	input.rightStickDeadZone = bindings.at("rightStickDeadZone").get<float>();
	input.axisPressThreshold = bindings.at("axisPressThreshold").get<float>();
	input.axisReleaseThreshold = bindings.at("axisReleaseThreshold").get<float>();
	input.moveStick = ReadIndexedChoice<GameInputBindings::MoveStick>(
	    bindings.at("moveStick"), kStickNames, "Unsupported gameplay move stick.");
	input.dpadMovement = bindings.at("dpadMovement").get<bool>();
	input.gamepadJump = ReadInputGamepadButton(bindings.at("gamepadJump"));
	input.gamepadInteract = ReadInputGamepadButton(bindings.at("gamepadInteract"));
	ReadCameraBindings(input.camera, bindings.at("camera"));
	ReadUIBindings(input.ui, bindings.at("ui"));
}

nlohmann::json WriteNamedActions(const std::vector<GameActionBinding> &actions) {
	auto actionsJson = nlohmann::json::array();

	for (const auto &action : actions) {
		nlohmann::json entry{{"name", action.name},
		                     {"keyboard", WriteOptionalKey(action.keyboard)},
		                     {"mouse", WriteMouseButton(action.mouse)},
		                     {"gamepad", WriteGamepadButton(action.gamepad)},
		                     {"gamepadAxis", WriteOptionalButton(action.gamepadAxis,
		                                                    GameActionBinding::kGamepadAxisOptions)}};
		actionsJson.push_back(std::move(entry));
	}
	return actionsJson;
}

void ReadNamedActions(std::vector<GameActionBinding> &actions, const nlohmann::json &entries) {
	if (!entries.is_array() ||
	    entries.size() > GameActionBinding::kMaximumCount)
		throw std::runtime_error("Named input actions must be an array "
		                         "of up to 32 entries.");
	for (const auto &entry : entries) {
		GameActionBinding action;
		action.name = entry.at("name").get<std::string>();
		action.keyboard = ReadOptionalKey(entry.at("keyboard"), "Unsupported action key.");

		constexpr auto buttonError = "Unsupported action button or axis.";
		action.mouse = ReadButton(entry.at("mouse"), GameActionBinding::kMouseOptions, buttonError);
		action.gamepad = ReadButton(entry.at("gamepad"), GameActionBinding::kGamepadOptions, buttonError);
		action.gamepadAxis = ReadButton(entry.at("gamepadAxis"), GameActionBinding::kGamepadAxisOptions, buttonError);
		actions.push_back(std::move(action));
	}
}
} // namespace

bool GameConfigDocument::Write(const GameConfig &config, nlohmann::json &document,
                               std::string &error) {
	try {
		error.clear();

		if (!config.IsValid()) {
			throw std::runtime_error("Game startup settings are invalid.");
		}

		auto vector = [](const auto &v) {
			return nlohmann::json::array({v.x, v.y, v.z});
		};

		// Keep the required lighting keys for existing version 19 readers.
		const ShadowSettings shadows;
		const auto &cameraPose = config.fallbackCamera;
		document = {
		    {"format", kGameConfigFormat},
		    {"version", GameConfig::kCurrentVersion},
		    {"gamepadEnabled", config.gamepadEnabled},
		    {"fullscreen", config.fullscreen},
		    {"verticalSync", config.verticalSync},
		    {"frameTimeLimit", config.frameTimeLimit},
		    {"rigidBodyGravity", config.rigidBodyGravity},
		    {"cameraRelativeMovement", config.cameraRelativeMovement},
		    {"input", WriteInputBindings(config.input)},
		    {"actions", WriteNamedActions(config.actions)},
		    {"settingsId", config.settingsId},
		    {"persistentScriptKeys", config.persistentScriptKeys},
		    {"lighting",
		     {{"direction", {1.0f, -1.0f, 1.0f}},
		      {"color", {1.0f, 1.0f, 1.0f}},
		      {"intensity", 0.8f},
		      {"ambient", config.lighting.ambient},
		      {"shadows",
		       {{"enabled", shadows.enabled},
		        {"resolution", shadows.resolution},
		        {"extent", shadows.extent},
		        {"strength", shadows.strength},
		        {"bias", shadows.bias},
		        {"normalBias", shadows.normalBias}}}}},
		    {"title", config.title},
		    {"width", config.width},
		    {"height", config.height},
		    {"scene", PathUtils::ToUtf8(config.scenePath)},
		    {"camera",
		     {{"position", vector(cameraPose.position)},
		      {"target", vector(cameraPose.target)},
		      {"up", vector(cameraPose.up)}}}};
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

bool GameConfig::Save(const std::filesystem::path &path,
                      std::string &error, bool overwrite) const {
	try {
		std::string text;

		if (!Serialize(text, error)) {
			return false;
		}

		if (path.empty()) {
			throw std::invalid_argument(
			    "Choose a game configuration destination.");
		}

		// 起動設定の相対パスは、Loadと同じ作業ディレクトリ基準を保持する。
		return FileUtils::WriteTextAtomically(std::filesystem::absolute(path),
		                                      text, error, overwrite);
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

namespace {
bool ReadGameConfig(GameConfig &config, std::string &error, const auto &parse) {
	try {
		return GameConfigDocument::Read(config, parse(), error);
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}
} // namespace

bool GameConfig::Load(const std::filesystem::path &path, std::string &error) {
	return ReadGameConfig(*this, error, [&] {
		auto file = FileUtils::OpenBinaryInput(path, "Could not open game.json.");
		return nlohmann::json::parse(file);
	});
}

bool GameConfig::Deserialize(std::string_view text, std::string &error) {
	return ReadGameConfig(*this, error, [&] { return nlohmann::json::parse(text); });
}

namespace {
void ValidateGameConfigVersion(const nlohmann::json &data) {
	if (data.at("format") != kGameConfigFormat ||
	    !data.at("version").is_number_integer() ||
	    data.at("version") != GameConfig::kCurrentVersion) {
		throw std::runtime_error("Unsupported game configuration.");
	}
}
} // namespace

bool GameConfigDocument::Read(GameConfig &config, const nlohmann::json &data,
                              std::string &error) {
	try {
		error.clear();
		ValidateGameConfigVersion(data);

		const auto readIntegerDimension = [&](const char *key) -> const nlohmann::json & {
			const auto &value = data.at(key);
			if (!value.is_number_integer()) {
				throw std::runtime_error("Unsupported game configuration.");
			}
			return value;
		};
		const auto &width = readIntegerDimension("width");
		const auto &height = readIntegerDimension("height");

		// 大きな整数が int への変換で切り詰められる前に範囲を確認する。
		const auto inRange = [](const auto &value) {
			return value >= GameConfig::kMinimumWindowDimension &&
			       value <= GameConfig::kMaximumWindowDimension;
		};
		if (!inRange(width) || !inRange(height)) {
			throw std::runtime_error(
			    "Window dimensions are outside the supported range.");
		}

		GameConfig candidate;
		candidate.title = data.at("title").get<std::string>();
		candidate.width = width.get<int>();
		candidate.height = height.get<int>();
		candidate.fullscreen = data.at("fullscreen").get<bool>();
		candidate.verticalSync = data.at("verticalSync").get<bool>();
		candidate.frameTimeLimit = data.at("frameTimeLimit").get<float>();
		const auto &gravity = data.at("rigidBodyGravity");
		if (!gravity.is_array() || gravity.size() != 3 ||
		    !std::ranges::all_of(gravity, [](const auto &value) { return value.is_number(); }))
			throw std::runtime_error("Rigid body gravity needs three numbers.");
		candidate.rigidBodyGravity = gravity.get<std::array<float, 3>>();
		candidate.scenePath =
		    PathUtils::FromUtf8(data.at("scene").get<std::string>());
		ReadInputBindings(candidate.input, data.at("input"));

		if (!data.at("cameraRelativeMovement").is_boolean()) {
			throw std::runtime_error("Movement space must be a boolean.");
		}

		candidate.cameraRelativeMovement =
		    data.at("cameraRelativeMovement").get<bool>();

		{
			const auto &light = data.at("lighting");
			if (!light.at("ambient").is_number()) {
				throw std::runtime_error("Ambient light must be a number.");
			}
			candidate.lighting.ambient = light.at("ambient").get<float>();
		}

		if (!data.at("gamepadEnabled").is_boolean()) {
			throw std::runtime_error("Gamepad input must be a boolean.");
		}

		candidate.gamepadEnabled = data.at("gamepadEnabled").get<bool>();

		ReadNamedActions(candidate.actions, data.at("actions"));

		candidate.settingsId = data.at("settingsId").get<std::string>();
		candidate.persistentScriptKeys =
		    data.at("persistentScriptKeys").get<std::vector<std::string>>();

		const auto &camera = data.at("camera");
		candidate.fallbackCamera = {ReadVector(camera.at("position")),
		                            ReadVector(camera.at("target")),
		                            ReadVector(camera.at("up"))};

		if (!candidate.IsValid()) {
			throw std::runtime_error("Game startup settings are invalid.");
		}

		config = std::move(candidate);
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}
