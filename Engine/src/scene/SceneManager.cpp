#include "scene/SceneManager.h"
#include "core/Logger.h"

#include <cmath>
#include <exception>
#include <format>
#include <utility>

bool SceneManager::Initialize(std::unique_ptr<IScene> nextScene) {
	if (!nextScene) {
		Logger::Error("SceneManager::Initialize: シーンが無効です。");
		return false;
	}

	if (currentScene_) {
		Logger::Error(
		    "SceneManager::Initialize: シーンは初期化済みです。");
		return false;
	}

	bool initialized = false;

	try {
		initialized = nextScene->Initialize();
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "次のシーンの初期化中に例外が発生しました: {}", error.what()));
	}

	if (!initialized) {
		// 初期化途中まで作成されたリソースも解放する
		nextScene->Finalize();

		Logger::Error(
		    "シーンの初期化に失敗しました。");
		return false;
	}

	currentScene_ = std::move(nextScene);

	Logger::Info("シーンを初期化しました。");
	return true;
}

bool SceneManager::Update(float deltaTime) {
	if (!currentScene_) {
		Logger::Error("SceneManager::Update: シーンがありません。");
		return false;
	}

	if (!std::isfinite(deltaTime) || deltaTime < 0.0f) {
		Logger::Error("SceneManager::Update: 経過時間が無効です。");
		return false;
	}

	return currentScene_->Update(deltaTime);
}

void SceneManager::Draw() const {
	if (!currentScene_) {
		Logger::Error("SceneManager::Draw: シーンがありません。");
		return;
	}

	currentScene_->Draw();
}

void SceneManager::Finalize() {
	if (currentScene_) {
		currentScene_->Finalize();
		currentScene_.reset();
	}
}

bool SceneManager::RequestClose() {
	return !currentScene_ || currentScene_->RequestClose();
}

bool SceneManager::IsCloseApproved() const {
	return currentScene_ && currentScene_->IsCloseApproved();
}

std::string SceneManager::GetWindowTitle() const {
	return currentScene_ ? currentScene_->GetWindowTitle() : std::string{};
}
