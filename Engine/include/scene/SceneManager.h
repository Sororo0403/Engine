#pragma once

#include "scene/IScene.h"

#include <memory>
#include <string>

/// <summary>
/// 起動時に生成されるアプリケーションのシーンを管理する
/// </summary>
class SceneManager {
  public:
	SceneManager() = default;

	SceneManager(const SceneManager &) = delete;
	SceneManager &operator=(const SceneManager &) = delete;

	/// <summary>
	/// アプリケーションのシーンを初期化する
	/// </summary>
	/// <param name="nextScene">未初期化のシーン。所有権をこのクラスへ渡す</param>
	/// <returns>true:初期化成功 false:シーンが無効、初期化済み、または初期化失敗</returns>
	bool Initialize(std::unique_ptr<IScene> nextScene);

	/// <summary>
	/// 現在のシーンを更新する
	/// </summary>
	/// <param name="deltaTime">前フレームからの経過時間。単位は秒</param>
	/// <returns>true:成功 false:シーンなし、時間が無効、または更新失敗</returns>
	bool Update(float deltaTime);

	/// <summary>
	/// 現在のシーンを描画する
	/// </summary>
	void Draw() const;

	/// <summary>
	/// 現在のシーンを解放する。GPUの利用完了後に呼び出す
	/// </summary>
	void Finalize();

	/// <summary>
	/// 現在のシーンへ終了要求を渡す
	/// </summary>
	/// <returns>true:直ちに終了可能 false:終了を保留または取り消す</returns>
	bool RequestClose();

	/// <summary>
	/// 保留していた終了が許可されたか取得する
	/// </summary>
	/// <returns>true:終了可能 false:終了しない</returns>
	bool IsCloseApproved() const;

	/// <summary>
	/// 現在のシーンが指定するウィンドウタイトルを取得する
	/// </summary>
	/// <returns>UTF-8のタイトル。指定がない場合は空文字列</returns>
	std::string GetWindowTitle() const;

  private:
	std::unique_ptr<IScene> currentScene_;
};
