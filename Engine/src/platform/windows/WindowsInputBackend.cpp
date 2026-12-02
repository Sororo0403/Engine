#include "platform/windows/WindowsInputBackend.h"
#include "core/Logger.h"

#include <array>
#include <format>
#include <vector>

namespace {
using namespace GameInput::v4;

bool IsDeviceUnavailable(HRESULT result) {
	return result == GAMEINPUT_E_DEVICE_NOT_FOUND ||
	       result == GAMEINPUT_E_DEVICE_DISCONNECTED;
}

bool IsReadingUnavailable(HRESULT result) {
	return result == GAMEINPUT_E_READING_NOT_FOUND || IsDeviceUnavailable(result);
}

HRESULT ResolveAggregateDevice(IGameInput &input, const APP_LOCAL_DEVICE_ID &id,
                               Microsoft::WRL::ComPtr<IGameInputDevice> &device) {
	if (device)
		return S_OK;
	const HRESULT result = input.FindDeviceFromId(&id, device.GetAddressOf());
	// 作成直後など、まだ取得できない場合は次フレームに再試行する。
	if (IsDeviceUnavailable(result))
		return S_FALSE;
	if (FAILED(result))
		return result;
	return device ? S_OK : S_FALSE;
}
} // namespace

WindowsInputBackend::WindowsInputBackend(HWND hwnd, bool enableGamepad)
    : hwnd_(hwnd), enableGamepad_(enableGamepad) {
}

WindowsInputBackend::~WindowsInputBackend() {
	Finalize();
}

bool WindowsInputBackend::Initialize() {
	using namespace GameInput::v4;

	if (gameInput_) {
		Logger::Error("WindowsInputBackend::Initialize: 初期化済みです。");
		return false;
	}

	if (!IsWindow(hwnd_)) {
		Logger::Error("入力対象のウィンドウが無効です。");
		return false;
	}

	HRESULT hr = GameInputCreate(gameInput_.GetAddressOf());

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("GameInputの初期化に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	hr = gameInput_->CreateAggregateDevice(GameInputKindKeyboard,
	                                       &keyboardDeviceId_);

	if (FAILED(hr)) {
		Logger::Error(std::format("キーボードの集約デバイス作成に失敗しました。"
		                          "HRESULT=0x{:08X}",
		                          static_cast<unsigned long>(hr)));

		Finalize();
		return false;
	}

	keyboardAggregateCreated_ = true;
	keyboardHadReading_ = false;

	hr = gameInput_->CreateAggregateDevice(GameInputKindMouse, &mouseDeviceId_);

	if (FAILED(hr)) {
		Logger::Error(std::format("マウスの集約デバイス作成に失敗しました。"
		                          "HRESULT=0x{:08X}",
		                          static_cast<unsigned long>(hr)));
		Finalize();
		return false;
	}

	mouseAggregateCreated_ = true;
	mouseHadReading_ = false;

	// デバイスのインターフェース取得は、入力更新時に行う
	Logger::Info("GameInputとキーボード・マウスの集約機能を初期化しました。");
	return true;
}

bool WindowsInputBackend::Update(InputState &state) {
	state = {};

	if (!gameInput_) {
		Logger::Error("WindowsInputBackend::Update: 初期化されていません。");
		return false;
	}

	const bool focused = GetForegroundWindow() == hwnd_;
	if (!focused) {
		// 復帰時に非アクティブ中の移動量を反映しない
		ResetMouseReading();
		return true;
	}

	if (!ReadKeyboard(state.keyboard) || !ReadMouse(state.mouse) ||
	    (enableGamepad_ && !ReadGamepad(state.gamepad))) {
		ResetMouseReading();
		return false;
	}

	state.active = true;
	return true;
}

void WindowsInputBackend::Finalize() {
	ResetMouseReading();

	keyboardDevice_.Reset();
	keyboardHadReading_ = false;

	if (gameInput_ && mouseAggregateCreated_) {
		const HRESULT hr = gameInput_->DisableAggregateDevice(&mouseDeviceId_);

		if (FAILED(hr)) {
			Logger::Warning(std::format("マウスの集約解除に失敗しました。"
			                            "HRESULT=0x{:08X}",
			                            static_cast<unsigned long>(hr)));
		}
	}

	mouseAggregateCreated_ = false;
	mouseDeviceId_ = {};

	if (gameInput_ && keyboardAggregateCreated_) {
		const HRESULT hr =
		    gameInput_->DisableAggregateDevice(&keyboardDeviceId_);

		if (FAILED(hr)) {
			Logger::Warning(std::format("キーボードの集約解除に失敗しました。"
			                            "HRESULT=0x{:08X}",
			                            static_cast<unsigned long>(hr)));
		}
	}

	keyboardAggregateCreated_ = false;
	keyboardDeviceId_ = {};

	gameInput_.Reset();
}

Key WindowsInputBackend::ToKey(unsigned int virtualKey) {
	if (virtualKey >= 'A' && virtualKey <= 'Z') {
		return static_cast<Key>(static_cast<std::size_t>(Key::A) + virtualKey -
		                        'A');
	}

	if (virtualKey >= '0' && virtualKey <= '9') {
		return static_cast<Key>(static_cast<std::size_t>(Key::DIGIT_0) +
		                        virtualKey - '0');
	}

	static constexpr auto specialKeys = [] {
		std::array<Key, 256> keys{};
		keys.fill(Key::UNKNOWN);
		keys[VK_SPACE] = Key::SPACE;
		keys[VK_F2] = Key::F2;
		keys[VK_F5] = Key::F5;
		keys[VK_F6] = Key::F6;
		keys[VK_F7] = Key::F7;
		keys[VK_F8] = Key::F8;
		keys[VK_RETURN] = Key::ENTER;
		keys[VK_ESCAPE] = Key::ESCAPE;
		keys[VK_TAB] = Key::TAB;
		keys[VK_BACK] = Key::BACKSPACE;
		keys[VK_DELETE] = Key::DELETE_KEY;
		keys[VK_LEFT] = Key::LEFT;
		keys[VK_RIGHT] = Key::RIGHT;
		keys[VK_UP] = Key::UP;
		keys[VK_DOWN] = Key::DOWN;
		keys[VK_SHIFT] = Key::SHIFT;
		keys[VK_LSHIFT] = Key::SHIFT;
		keys[VK_RSHIFT] = Key::SHIFT;
		keys[VK_CONTROL] = Key::CTRL;
		keys[VK_LCONTROL] = Key::CTRL;
		keys[VK_RCONTROL] = Key::CTRL;
		keys[VK_MENU] = Key::ALT;
		keys[VK_LMENU] = Key::ALT;
		keys[VK_RMENU] = Key::ALT;
		return keys;
	}();
	return virtualKey < specialKeys.size() ? specialKeys[virtualKey] : Key::UNKNOWN;
}

bool WindowsInputBackend::ReadKeyboard(Keyboard::State &states) {
	using namespace GameInput::v4;

	states.fill(false);

	if (!gameInput_ || !keyboardAggregateCreated_) {
		Logger::Error("WindowsInputBackend::ReadKeyboard: 未初期化です。");
		return false;
	}

	const HRESULT deviceResult = ResolveAggregateDevice(
	    *gameInput_.Get(), keyboardDeviceId_, keyboardDevice_);
	if (FAILED(deviceResult)) {
		Logger::Error(std::format("集約キーボードの取得に失敗しました。"
		                          "HRESULT=0x{:08X}",
		                          static_cast<unsigned long>(deviceResult)));
		return false;
	}
	if (deviceResult == S_FALSE)
		return true;

	Microsoft::WRL::ComPtr<IGameInputReading> reading;

	const HRESULT hr = gameInput_->GetCurrentReading(
	    GameInputKindKeyboard, keyboardDevice_.Get(), reading.GetAddressOf());

	if (IsReadingUnavailable(hr)) {
		// 毎フレーム出力せず、取得できていた状態から途切れた時だけ記録する
		if (keyboardHadReading_) {
			Logger::Warning(std::format("キーボードの入力取得が途切れました。"
			                            "HRESULT=0x{:08X}",
			                            static_cast<unsigned long>(hr)));
		}

		keyboardHadReading_ = false;

		if (hr != GAMEINPUT_E_READING_NOT_FOUND) {
			keyboardDevice_.Reset();
		}

		return true;
	}

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("キーボード状態の取得に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	if (!keyboardHadReading_) {
		Logger::Info("集約キーボードの入力取得を開始しました。");
	}

	keyboardHadReading_ = true;

	const uint32_t keyCount = reading->GetKeyCount();

	if (keyCount == 0) {
		return true;
	}

	std::vector<GameInputKeyState> keyStates(keyCount);

	const uint32_t count = reading->GetKeyState(keyCount, keyStates.data());

	for (uint32_t i = 0; i < count; ++i) {
		const Key key = ToKey(keyStates[i].virtualKey);

		if (key != Key::UNKNOWN) {
			states[static_cast<std::size_t>(key)] = true;
		}
	}

	return true;
}

bool WindowsInputBackend::ReadGamepad(GamepadState &state) {
	using namespace GameInput::v4;

	state = {};

	Microsoft::WRL::ComPtr<IGameInputReading> reading;

	const HRESULT hr = gameInput_->GetCurrentReading(
	    GameInputKindGamepad, nullptr, reading.GetAddressOf());

	if (IsReadingUnavailable(hr)) {
		return true;
	}

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "コントローラー状態の取得に失敗しました。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	GameInputGamepadState nativeState{};

	if (!reading->GetGamepadState(&nativeState)) {
		Logger::Error("コントローラー状態の読み取りに失敗しました。");
		return false;
	}

	// 共通ボタンとGameInputのボタンの対応表
	struct ButtonMapping {
		GamepadButton button = GamepadButton::SOUTH;
		GameInputGamepadButtons flag;
	};

	static constexpr ButtonMapping mappings[] = {
	    {GamepadButton::SOUTH, GameInputGamepadA},
	    {GamepadButton::EAST, GameInputGamepadB},
	    {GamepadButton::WEST, GameInputGamepadX},
	    {GamepadButton::NORTH, GameInputGamepadY},

	    {GamepadButton::DPAD_UP, GameInputGamepadDPadUp},
	    {GamepadButton::DPAD_DOWN, GameInputGamepadDPadDown},
	    {GamepadButton::DPAD_LEFT, GameInputGamepadDPadLeft},
	    {GamepadButton::DPAD_RIGHT, GameInputGamepadDPadRight},

	    {GamepadButton::LEFT_SHOULDER, GameInputGamepadLeftShoulder},
	    {GamepadButton::RIGHT_SHOULDER, GameInputGamepadRightShoulder},

	    {GamepadButton::LEFT_STICK, GameInputGamepadLeftThumbstick},
	    {GamepadButton::RIGHT_STICK, GameInputGamepadRightThumbstick},

	    {GamepadButton::MENU, GameInputGamepadMenu},
	    {GamepadButton::VIEW, GameInputGamepadView},
	};

	for (const auto &mapping : mappings) {
		const auto index = static_cast<std::size_t>(mapping.button);

		state.buttons[index] =
		    (nativeState.buttons & mapping.flag) != GameInputGamepadNone;
	}

	state.leftStick = {nativeState.leftThumbstickX,
	                   nativeState.leftThumbstickY};

	state.rightStick = {nativeState.rightThumbstickX,
	                    nativeState.rightThumbstickY};

	state.leftTrigger = nativeState.leftTrigger;
	state.rightTrigger = nativeState.rightTrigger;
	state.connected = true;

	return true;
}

bool WindowsInputBackend::ReadMouse(MouseState &state) {
	using namespace GameInput::v4;

	state = {};

	if (!gameInput_ || !mouseAggregateCreated_) {
		Logger::Error("WindowsInputBackend::ReadMouse: 未初期化です。");
		return false;
	}

	const HRESULT deviceResult = ResolveAggregateDevice(
	    *gameInput_.Get(), mouseDeviceId_, mouseDevice_);
	if (FAILED(deviceResult)) {
		Logger::Error(std::format("集約マウスの取得に失敗しました。"
		                          "HRESULT=0x{:08X}",
		                          static_cast<unsigned long>(deviceResult)));
		return false;
	}
	if (deviceResult == S_FALSE)
		return true;

	Microsoft::WRL::ComPtr<IGameInputReading> reading;

	const HRESULT hr = gameInput_->GetCurrentReading(
	    GameInputKindMouse, mouseDevice_.Get(), reading.GetAddressOf());

	if (IsReadingUnavailable(hr)) {
		if (mouseHadReading_) {
			Logger::Warning(std::format("マウスの入力取得が途切れました。"
			                            "HRESULT=0x{:08X}",
			                            static_cast<unsigned long>(hr)));
		}

		ResetMouseReading();
		return true;
	}

	if (FAILED(hr)) {
		ResetMouseReading();

		Logger::Error(
		    std::format("マウス状態の取得に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	GameInputMouseState nativeState{};

	if (!reading->GetMouseState(&nativeState)) {
		ResetMouseReading();
		Logger::Error("マウス状態の読み取りに失敗しました。");
		return false;
	}

	if (!mouseHadReading_) {
		Logger::Info("集約マウスの入力取得を開始しました。");
	}

	mouseHadReading_ = true;

	struct ButtonMapping {
		MouseButton button = MouseButton::LEFT;
		GameInputMouseButtons flag;
	};

	static constexpr ButtonMapping mappings[] = {
	    {MouseButton::LEFT, GameInputMouseLeftButton},
	    {MouseButton::RIGHT, GameInputMouseRightButton},
	    {MouseButton::MIDDLE, GameInputMouseMiddleButton},
	    {MouseButton::BUTTON4, GameInputMouseButton4},
	    {MouseButton::BUTTON5, GameInputMouseButton5},
	};

	for (const auto &mapping : mappings) {
		const auto index = static_cast<std::size_t>(mapping.button);

		state.buttons[index] =
		    (nativeState.buttons & mapping.flag) != GameInputMouseNone;
	}

	// GameInputの累積値から、前回取得時との差分を求める
	if (mouseReadingValid_) {
		state.deltaX = nativeState.positionX - previousMouseState_.positionX;
		state.deltaY = nativeState.positionY - previousMouseState_.positionY;

		state.wheelX = nativeState.wheelX - previousMouseState_.wheelX;
		state.wheelY = nativeState.wheelY - previousMouseState_.wheelY;
	}

	previousMouseState_ = nativeState;
	mouseReadingValid_ = true;

	// UIなどで使うカーソル座標は、相対移動量とは別に取得する
	POINT position{};

	if (GetCursorPos(&position) && ScreenToClient(hwnd_, &position)) {
		state.positionValid = true;
		state.positionX = position.x;
		state.positionY = position.y;
	}

	state.connected = true;
	return true;
}

void WindowsInputBackend::ResetMouseReading() {
	mouseDevice_.Reset();
	previousMouseState_ = {};
	mouseReadingValid_ = false;
	mouseHadReading_ = false;
}
