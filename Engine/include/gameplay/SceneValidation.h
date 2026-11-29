#pragma once
#include "graphics/camera/CameraPose.h"
#include "scene/SceneObjectId.h"
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class CollisionWorld;
class Scene;
struct AnimationClipComponent;
struct AnimationClipTrack;
struct GameActionBinding;
struct SceneObject;

/// <summary>
/// 再生に必要なコンポーネント設定や初期配置の検証結果
/// </summary>
struct SceneValidationIssue {
	SceneObjectId objectId = 0;
	std::string message;
	std::filesystem::path assetPath;
	// 遷移先のシーンにある問題物体。objectIdは参照元の物体。
	SceneObjectId destinationObjectId = 0;
	// 依存ファイルに問題がある場合、そのファイルを読み込むモデル本体。
	std::filesystem::path modelPath;
	// 名前付き入力の検査で見つかった、設定を修正する操作名。
};

namespace SceneValidation {
/// トラックの対象を確認する。問題がなければ空文字列を返す。
std::string_view InspectAnimationTarget(const SceneObject *object,
                                        const AnimationClipTrack &track);

/// 解決済みクリップの対象を物体一覧で確認する。問題がなければ空文字列を返す。
std::string_view InspectAnimationTargets(
    const AnimationClipComponent &clip,
    const std::map<SceneObjectId, SceneObject> &objects);

/// <summary>
/// 再生時と共通の設定・追従姿勢・衝突処理で、編集シーンの問題を列挙する
/// </summary>
/// <param name="scene">変更しない検証対象。空のシーンも有効</param>
/// <param name="fallbackPose">Primary Cameraがない場合の描画姿勢</param>
/// <param name="resolveInitialPose">true:開始時の追従姿勢と復帰配置を検証 false:現在のワールド姿勢と明示的な復帰先を検証。保持中の開始位置は呼び出し側で確認する</param>
/// <param name="previousWorld">指定時は形状と変形が一致する既存の障害物を再利用する</param>
/// <returns>検出した問題。空なら再生設定は有効。リソースファイルの有無やGPU描画は検証しない</returns>
/// <remarks>前提となる設定が不正な場合、その設定に依存する衝突検証は修正後に再実行する</remarks>
std::vector<SceneValidationIssue>
Inspect(const Scene &scene, const CameraPose &fallbackPose = CameraPose{},
        bool resolveInitialPose = true,
        const CollisionWorld *previousWorld = nullptr);
/// <summary>
/// Trigger Actionsが参照する名前付き操作を、現在のゲーム設定と照合する
/// </summary>
/// <param name="scene">変更しない検証対象</param>
/// <param name="bindings">Playとゲーム出力で使用する名前付き操作一覧</param>
/// <returns>削除された操作、または入力機器に割り当てられていない操作を使う物体と原因</returns>
std::vector<SceneValidationIssue>
InspectInputs(const Scene &scene, std::span<const GameActionBinding> bindings);

/// 起動や遷移の入力設定を確認する。失敗時は最初の問題の理由と物体IDを返す。
/// 成功時はエラーを空にし、指定された物体IDを0に戻す。
bool ValidateInputs(const Scene &scene, std::span<const GameActionBinding> bindings,
                    std::string &error, SceneObjectId *invalidObject);

/// <summary>物体一覧を直接検査する。Sceneの作成や複製は行わない</summary>
std::vector<SceneValidationIssue>
InspectInputs(const std::map<SceneObjectId, SceneObject> &objects,
              std::span<const GameActionBinding> bindings);
} // namespace SceneValidation
