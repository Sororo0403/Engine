#pragma once

#include <string>

/// <summary>
/// シーン共通のライフサイクルを定義する
/// </summary>
class IScene {
  public:
	virtual ~IScene() = default;

	/// <summary>
	/// シーンを初期化する
	/// </summary>
	/// <returns>true:成功 false:初期化失敗</returns>
	virtual bool Initialize() = 0;

	/// <summary>
	/// シーンの状態を更新する
	/// </summary>
	/// <param name="deltaTime">前フレームからの経過時間。単位は秒</param>
	/// <returns>true:成功 false:更新失敗</returns>
	virtual bool Update(float deltaTime) = 0;

	/// <summary>
	/// シーンを描画する
	/// </summary>
	virtual void Draw() const = 0;

	/// <summary>
	/// 破棄前に追加の終了処理が必要なシーンで使用する。GPUの利用完了後に呼び出す
	/// </summary>
	virtual void Finalize() {}

	/// <summary>
	/// アプリケーションの終了要求を受け取る。UIフレーム開始前に呼び出す
	/// </summary>
	/// <returns>true:直ちに終了可能 false:終了を保留または取り消す</returns>
	virtual bool RequestClose() {
		return true;
	}

	/// <summary>
	/// 保留していた終了の許可、またはシーンからの終了要求を取得する
	/// </summary>
	/// <returns>true:終了可能 false:終了しない</returns>
	virtual bool IsCloseApproved() const = 0;

	/// <summary>
	/// メインウィンドウへ表示するタイトルを取得する
	/// </summary>
	/// <returns>UTF-8のタイトル。空の場合は現在のタイトルを維持する</returns>
	virtual std::string GetWindowTitle() const {
		return {};
	}
};
