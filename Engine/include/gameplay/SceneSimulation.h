#pragma once
#include "animation/SceneAnimations.h"
#include "animation/SceneAnimators.h"
#include "particles/SceneParticles.h"

#include "gameplay/GameActionState.h"
#include <span>

#include "gameplay/CharacterController.h"
#include "gameplay/CharacterRuntimeState.h"
#include "gameplay/FollowCameraOrbit.h"
#include "gameplay/SceneMotion.h"
#include "gameplay/ScenePhysics.h"
#include "gameplay/SceneScripts.h"
#include "graphics/camera/CameraPose.h"
#include "physics/CollisionEvents.h"
#include "physics/CollisionWorld.h"
#include "physics/TriggerWorld.h"
#include "scene/Scene.h"
#include "scene/SceneActiveChange.h"
#include "scene/SceneAudioActions.h"
#include "ui/SceneUI.h"
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

struct SceneControls;

/// <summary>
/// 編集シーンから独立した再生用シーンで、移動・追従・復帰を実行する
/// </summary>
class SceneSimulation {

  public:
	/// <summary>
	/// 次に再生するシーンの剛体に適用するワールド重力を設定する
	/// </summary>
	void SetRigidBodyGravity(const std::array<float, 3> &gravity) {
		rigidBodyGravity_ = {gravity[0], gravity[1], gravity[2]};
	}



	/// <summary>
	/// 現在適用中の骨・ノード姿勢を描画用の共有参照で取得する
	/// </summary>
	/// <param name="poses">成功時だけ置き換える物体と姿勢の一覧</param>
	/// <param name="error">失敗理由</param>
	/// <returns>true:成功 false:対象・階層が無効</returns>
	bool GetAnimatorPoses(std::vector<AnimatorDrawPose> &poses,
	                      std::string &error) const {
		return animators_.Snapshot(scene_, poses, error);
	}

	/// <summary>
	/// 描画直前の粒子をワールド座標で複製する
	/// </summary>
	/// <param name="batches">成功時だけ置き換える描画データ</param>
	/// <param name="error">失敗理由</param>
	/// <returns>true:成功 false:階層・粒子が無効</returns>
	bool GetParticles(std::vector<ParticleDrawBatch> &batches,
	                  std::string &error) const {
		return particles_.Snapshot(scene_, batches, error);
	}

	/// <summary>
	/// ゲームの開始処理を実行せず、シーンの初期配置・物理・UIとLuaのコンパイルを検証する
	/// </summary>
	/// <param name="source">変更しない検証元</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <param name="fallbackPose">Cameraがない場合の姿勢</param>
	/// <param name="invalidObject">問題の物体ID。特定できない場合は0</param>
	/// <returns>true:準備可能 false:設定・配置・コンパイルが無効</returns>
	/// <remarks>遷移先のstartが前のシーンの共有データを必要とする場合も、初期化を先行実行しない</remarks>
	static bool Validate(const Scene &source, std::string &error,
	                     const CameraPose &fallbackPose,
	                     SceneObjectId &invalidObject);

	/// <summary>
	/// 遷移先でタグ付き到着地点へキャラクターを配置できるか、開始処理を実行せず検証する
	/// </summary>
	/// <param name="runtime">検証時に変更してよい使い捨てのシーン</param>
	/// <param name="tag">到着地点のタグ。空は配置済みの位置を使う</param>
	/// <param name="error">失敗理由</param>
	/// <param name="fallbackPose">Cameraがない場合の姿勢</param>
	/// <param name="invalidObject">遷移先の問題物体を返す。特定できない場合は0</param>
	/// <returns>true:準備可能 false:到着地点または開始時の設定が無効</returns>
	static bool ValidateArrival(Scene &&runtime, std::string_view tag,
	                            std::string &error, const CameraPose &fallbackPose,
	                            SceneObjectId &invalidObject);

	/// <summary>
	/// 全物体とシーン遷移で共有するLuaのgameを、変更しないJSONとして取得する
	/// </summary>
	/// <returns>次の更新まで有効なJSON。Start・Restart・Stopで空に戻る</returns>
	std::string_view GetSharedScriptData() const {
		return sharedScriptData_;
	}

	/// <summary>
	/// 宣言されたPrefab素材を、候補の確定前に準備する処理
	/// </summary>
	using PreparePrefabResources = std::function<bool(
	    std::span<const std::shared_ptr<const Scene>>, std::string &)>;

	struct ResourceLoaders {
		SceneAnimators::LoadModel loadAnimatorModel;
		PreparePrefabResources preparePrefabs;
	};

	/// 描画・音声側の素材準備を登録する。空の処理はCPU側の検証に任せ、停止後も登録を保持する。
	void SetResourceLoaders(ResourceLoaders loaders) {
		resourceLoaders_ = std::move(loaders);
	}

	/// <summary>
	/// コンポーネントを検証し、再生用シーンを複製する。失敗時は現在の再生状態を保持する
	/// </summary>
	/// <param name="source">変更しない編集シーン</param>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <param name="fallbackPose">Primary Cameraがない場合に使用する固定の描画姿勢</param>
	/// <param name="invalidObject">指定時は問題の物体IDを設定する。成功時や物体に紐付かない失敗では0</param>
	/// <param name="initialScriptData">スクリプトの開始前に共有テーブルへ読み込むJSONオブジェクト</param>
	/// <returns>true:再生開始 false:追加済みコンポーネントの設定や配置、または描画姿勢が無効</returns>
	bool Start(const Scene &source, std::string &error,
	           const CameraPose &fallbackPose = CameraPose{},
	           SceneObjectId *invalidObject = nullptr,
	           std::string_view initialScriptData = "{}");

	/// <summary>
	/// 再生中の有効設定をまとめて変更し、描画用シーン・衝突・Trigger・Cameraの選択を同期する
	/// </summary>
	/// <param name="changes">重複のない既存IDとローカル有効設定。空は無効</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <param name="invalidObject">指定時は問題のID。成功時や対象に紐付かない失敗では0</param>
	/// <returns>true:変更成功または同値 false:未再生、無効な対象・配置・コンポーネント。失敗時は全状態を保持する</returns>
	/// <remarks>継続するキャラクターの速度・入力・復帰情報と追従の補間状態を保持する。新しく有効になったキャラクターは現在位置で初期化する。無効な枝のローカル姿勢と子自身の設定は保持する</remarks>
	bool SetActive(std::span<const SceneActiveChange> changes,
	               std::string &error, SceneObjectId *invalidObject = nullptr);

	/// <summary>
	/// 1物体のローカル有効設定を変更する
	/// </summary>
	/// <param name="id">既存の物体ID</param>
	/// <param name="active">変更後の設定</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <param name="invalidObject">指定時は問題のID</param>
	/// <returns>true:成功または同値 false:未再生、対象や変更後の状態が無効。失敗時は全状態を保持する</returns>
	bool SetActive(SceneObjectId id, bool active, std::string &error,
	               SceneObjectId *invalidObject = nullptr);

	/// <summary>
	/// 再生を終了して複製データを破棄する
	/// </summary>
	void Stop();

	/// <summary>
	/// 再生用シーンを入力と時間から更新する
	/// </summary>
	/// <param name="seconds">有限な0以上の秒数</param>
	/// <param name="input">ワールドX/Z方向の移動とジャンプ</param>
	/// <param name="cameraInput">現在のPrimary Follow Cameraの旋回入力。0秒では反映しない</param>
	/// <param name="uiInput">ゲーム内UIの操作。0秒では押下を解除し、クリックしない</param>
	/// <param name="actions">今回の名前付き入力。更新時だけLuaのinput.actionsへ渡す</param>
	/// <param name="invalidObject">指定時は更新に失敗した物体のID。特定できなければ0</param>
	/// <param name="destinationBindings">遷移先の名前付き入力と照合する設定。空の一覧も検査対象</param>
	/// <param name="frameTimeLimit">1フレームで進める時間の上限（秒）。0なら無制限</param>
	/// <returns>true:更新成功 false:未再生または更新失敗</returns>
	bool Update(float seconds, const CharacterInput &input,
	            const OrbitCameraInput &cameraInput,
	            const UIInput &uiInput, std::span<const GameActionState> actions,
	            SceneObjectId *invalidObject,
	            std::span<const GameActionBinding> destinationBindings,
	            float frameTimeLimit = 0.0f);

	/// 試遊・配布版で読み取った移動とカメラ操作を一組で受け取る。
	bool UpdateWithControls(float seconds, const SceneControls &controls,
	                        const UIInput &uiInput, std::span<const GameActionState> actions,
	                        SceneObjectId *invalidObject,
	                        std::span<const GameActionBinding> destinationBindings,
	                        float frameTimeLimit);

	/// <summary>
	/// 開始・再開始・シーン遷移のたびに増える識別値を取得する。失敗では変えない
	/// </summary>
	/// <returns>物体IDの所属を識別する単調増加の値。未開始は0</returns>
	std::uint64_t GetSceneRevision() const {
		return sceneRevision_;
	}

	/// <summary>
	/// 遷移先から読み込んだ現在のシーンファイル。最初のシーンではnullptr
	/// </summary>
	const std::filesystem::path *GetLoadedScenePath() const {
		return origin_.path.get();
	}

	/// <summary>
	/// 現在のシーンの開始時データに物体があるか確認する
	/// </summary>
	bool HasSourceObject(SceneObjectId id) const {
		return origin_.snapshot && origin_.snapshot->Contains(id);
	}

	/// 現在のシーンの開始時データ。遷移後も元の開始時データを保持できる。
	std::shared_ptr<const Scene> GetRestartSource() const {
		return origin_.snapshot;
	}

	/// <summary>
	/// 再生状態を確認する
	/// </summary>
	/// <returns>true:再生中 false:停止中</returns>
	bool IsPlaying() const {
		return playing_;
	}

	/// <summary>
	/// 最後に成功した初期化・更新で確定したキャラクターの状態を取得する
	/// </summary>
	/// <returns>再生中のキャラクターの値。停止中、またはキャラクターなしの場合はnullopt</returns>
	std::optional<CharacterRuntimeState> GetCharacterState() const;

	SceneObjectId GetInputCharacterObjectId() const {
		return playing_ ? character_ : 0;
	}

	const CharacterSettings *GetInputCharacterSettings() const {
		const auto *object = scene_.FindObject(character_);
		return object && object->character ? &*object->character : nullptr;
	}

	/// <summary>
	/// Rendererから参照できる、アドレスが変わらない再生用シーンを取得する
	/// </summary>
	/// <returns>編集データとは独立したシーン</returns>
	const Scene &GetScene() const {
		return scene_;
	}

	/// <summary>
	/// 現在の描画に使用するCamera物体のIDを取得する
	/// </summary>
	/// <returns>現在有効なPrimary CameraのID。停止中または固定ビューの場合は0</returns>
	SceneObjectId GetCameraObjectId() const {
		return playing_ ? camera_ : 0;
	}

	/// <summary>
	/// Primary Cameraまたは固定カメラの描画姿勢を取得する。切り替え中は補間姿勢を返す
	/// </summary>
	/// <returns>再生時の描画姿勢</returns>
	const CameraPose &GetCameraPose() const {
		return pose_;
	}

	/// <summary>
	/// 描画カメラの投影設定を取得する。Primary Cameraがなければ標準設定を返す
	/// </summary>
	/// <returns>再生中の縦視野角と表示距離</returns>
	const CameraSettings &GetCameraSettings() const {
		return cameraSettings_;
	}

	/// <summary>
	/// 成功した開始・正の時間の更新で確定した音声要求を取得する。0秒更新・一時停止・失敗では保持する
	/// </summary>
	/// <returns>次の成功または停止まで有効な参照。同じrevisionは再実行しない</returns>
	SceneAudioActions GetAudioActions() const {
		return {audioRevision_, audioActions_};
	}

	/// <summary>
	/// ゲーム内操作による一時停止状態を取得する
	/// </summary>
	/// <returns>true:物理と時間の進行を停止中 false:通常進行</returns>
	bool IsGamePaused() const {
		return gamePaused_;
	}

	/// <summary>
	/// 確定済みのゲーム終了要求を取得する。アプリケーション側でPlay停止または終了に使う
	/// </summary>
	/// <returns>true:終了を要求済み false:通常の実行状態</returns>
	bool IsQuitRequested() const {
		return quitRequested_;
	}

	/// <summary>
	/// 最後のUpdateに失敗した理由を取得する。開始と更新の成功時は空になる
	/// </summary>
	/// <returns>次のUpdateまたは再生開始まで有効な失敗理由</returns>
	const std::string &GetLastUpdateError() const {
		return lastUpdateError_;
	}

	struct FailedSceneDestination {
		std::filesystem::path path;
		SceneObjectId objectId = 0;
		std::filesystem::path scriptPath;
	};

	/// <summary>
	/// 読み込み・到着処理・開始処理に失敗した遷移先を取得する。原因の物体が不明ならIDは0
	/// </summary>
	/// <returns>次の更新・再生開始・停止まで有効な遷移先。遷移に失敗していなければnullptr</returns>
	const FailedSceneDestination *GetFailedSceneDestination() const {
		return failedDestination_ ? &*failedDestination_ : nullptr;
	}

	/// <summary>
	/// 初期化済みLuaインスタンスの状態を、変更しないJSONとして参照する
	/// </summary>
	/// <param name="id">物体ID</param>
	/// <returns>状態。未初期化はnullopt。次の更新まで有効</returns>
	std::optional<std::string_view> GetScriptState(SceneObjectId id) const {
		return scripts_.GetState(id);
	}

	/// <summary>
	/// 一時停止・フォーカス喪失時に、ゲーム内UIの操作を解除する
	/// </summary>
	void CancelUIInput() {
		ui_.Cancel();
	}

	/// <summary>
	/// 現在のボタン表示と入力消費の状態を取得する
	/// </summary>
	/// <returns>次の更新・停止まで有効な読み取り専用の状態</returns>
	const SceneUI &GetUI() const {
		return ui_;
	}

  private:
	/// <summary>
	/// シーンを開始し、遷移の場合だけ共有データを引き継ぐ
	/// </summary>
	/// <param name="source">変更しない開始元</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <param name="fallbackPose">Cameraがない場合の姿勢</param>
	/// <param name="invalidObject">指定時は問題の物体ID</param>
	/// <param name="initialScriptData">開始時に使う共有テーブルのJSONオブジェクト</param>
	/// <param name="loadedScenePath">開始成功後に公開する遷移先のパス</param>
	/// <returns>true:開始成功 false:失敗。全実行状態を保持する</returns>
	bool StartScene(const Scene &source, std::string &error,
	                const CameraPose &fallbackPose,
	                SceneObjectId *invalidObject, std::string_view initialScriptData,
	                std::shared_ptr<const std::filesystem::path> loadedScenePath);

	bool RunStartup(std::string &error, SceneObjectId *invalidObject);
	bool PlayStartupClips(std::string &error, SceneObjectId *invalidObject);

	/// <summary>
	/// 次の正の時間の更新で操作を受け取るTrigger Actionsと、その原因イベント
	/// </summary>
	struct ActionSignal {
		SceneObjectId receiver = 0;
		TriggerAction::Event event = TriggerAction::Event::ENTER;
		SceneObjectId other = 0;
		std::optional<std::size_t> actionIndex = std::nullopt;
		bool delayElapsed = false;
	};

	/// <summary>
	/// 発火条件の確認後に予約した操作と、実行までに必要なシミュレーション時間
	/// </summary>
	struct DelayedTriggerAction {
		ActionSignal signal;
		double remaining = 0;
	};

	static constexpr std::size_t kMaximumDelayedTriggerActions = 1024;

	/// <summary>
	/// 作業用シミュレーションへ、シーンと継続中の実行状態を複製する
	/// </summary>
	/// <param name="source">複製元</param>
	void CopyFrom(const SceneSimulation &source);

	/// <summary>
	/// 検証済みの候補を、シーン本体のアドレスを保ったまま取り込む。
	/// Luaログは保持し、開始処理またはフレーム全体の確定後に出力する。
	/// </summary>
	/// <param name="source">取り込む候補</param>
	void AdoptCandidate(SceneSimulation &source);
	void CommitSceneUpdate(SceneSimulation &candidate);
	template <class Source>
	void TransferState(Source &&source);

	bool RefreshWithoutAdvancingTime(const SceneControls &controls,
	                                SceneObjectId *invalidObject);

	bool RunFrameTransaction(float seconds, const SceneControls &controls,
	                         const UIInput &uiInput, std::span<const GameActionState> actions,
	                         SceneObjectId *invalidObject);

	bool RunFrameInPlace(float seconds, const SceneControls &frameControls,
	                     const UIInput &uiInput, std::span<const GameActionState> actions,
	                     SceneObjectId *invalidObject);

	bool RestartCurrentScene(SceneObjectId *invalidObject);
	struct SceneLoadRequest;
	bool LoadSceneDestination(const SceneLoadRequest &request,
	                          std::span<const GameActionBinding> destinationBindings);

	bool AdvanceAndCollectCollisions(float seconds, const SceneControls &controls,
	                                 SceneObjectId *invalidObject);

	/// <summary>
	/// 操作の処理前に、物理・追従・復帰とTriggerの更新を行う
	/// </summary>
	/// <param name="seconds">有効な経過時間</param>
	/// <param name="controls">移動・ジャンプとPrimary Cameraの旋回入力</param>
	/// <returns>true:更新成功 false:更新失敗</returns>
	struct FrameUpdate;
	bool FailFrameObject(SceneObjectId id, std::string_view reason,
	                     SceneObjectId *invalidObject);
	bool AdvanceFrameMotion(FrameUpdate &frame, float seconds);
	bool AdvanceFrameCharacter(FrameUpdate &frame, SceneObjectId id,
	                           const SceneObject &object, CharacterController &controller,
	                           float seconds, const CharacterInput &input);
	bool AdvanceFrameObjects(FrameUpdate &frame, float seconds, const SceneControls &controls,
	                         SceneObjectId *invalidObject);
	bool FinalizeFrame(FrameUpdate &frame, float seconds, SceneObjectId *invalidObject);
	void CommitFrame(FrameUpdate &frame);

	bool Advance(float seconds, const SceneControls &controls,
	             SceneObjectId *invalidObject);

	/// <summary>
	/// 進入・退出を、発生時に有効なTrigger Actionsの受信先へ振り分ける
	/// </summary>
	/// <param name="events">振り分けるイベント</param>
	/// <param name="signals">末尾へ追加する受信先とイベント</param>
	void QueueActionSignals(std::span<const TriggerEvent> events,
	                        std::vector<ActionSignal> &signals) const;

	/// <summary>
	/// 更新後の接触から、条件に合う最初の進入と最後の退出を操作ごとに追加する
	/// </summary>
	/// <param name="signals">発火する操作の追加先</param>
	/// <param name="occupied">今回接触条件を満たす操作の一覧</param>
	void QueueOccupancySignals(
	    std::vector<ActionSignal> &signals,
	    std::set<std::pair<SceneObjectId, std::size_t>> &occupied) const;

	void CollectOccupiedActions(
	    std::set<std::pair<SceneObjectId, std::size_t>> &occupied) const;

	void QueueInteractionSignals(std::vector<ActionSignal> &signals) const;

	void QueueNamedInputSignals(std::span<const std::string_view> pressedActions,
	                            std::vector<ActionSignal> &signals) const;

	void CollectQueuedActionSignals(float seconds, std::vector<ActionSignal> &signals);

	struct TriggerFrameInput {
		float seconds = 0;
		bool interactPressed = false;
		std::span<const GameActionState> namedActions{};
		// 範囲内の名前付きInteractだけを遮る。INPUT_PRESSEDには影響しない。
		bool blockNamedInteraction = false;
	};

	/// <summary>
	/// 予約済みの検知と今回の検知から操作を集め、有効設定を一括変更してから音声要求を確定する
	/// </summary>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <param name="invalidObject">指定時は問題のIDを設定する</param>
	/// <param name="frame">今回の入力と遅延操作を進める時間。Play開始時は空</param>
	/// <returns>true:成功 false:設定や適用先の状態が無効</returns>
	struct TriggerActionBatch;
	enum class CollectedAction;
	static CollectedAction CollectGameAction(TriggerActionBatch &batch, const TriggerAction &action, std::string &error);
	CollectedAction CollectMovementAction(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action, std::string &error, SceneObjectId *invalidObject);
	CollectedAction CollectPlaybackAction(TriggerActionBatch &batch, const TriggerAction &action, const SceneObject *target, std::string &error, SceneObjectId *invalidObject);
	static CollectedAction CollectEffectAction(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action, const SceneObject *target, std::string &error, SceneObjectId *invalidObject);
	bool CollectActionOperation(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action,
	    const SceneObject *target, std::string &error, SceneObjectId *invalidObject);
	bool MatchesSignalAction(const TriggerActionBatch &batch, const ActionSignal &signal,
	                         const TriggerAction &action, std::size_t i,
	                         const TriggerFrameInput &frame,
	                         std::span<const std::string_view> interactionActions) const;
	bool ApplyTriggerTransformAnimations(const TriggerActionBatch &batch, Scene &candidate,
	                                     std::vector<SceneObjectId> &transformed,
	                                     std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerTeleports(const TriggerActionBatch &batch, std::string &error,
	                           SceneObjectId *invalidObject);
	bool CollectFrameTriggerActions(TriggerActionBatch &batch, const TriggerFrameInput &frame,
	                                std::string &error, SceneObjectId *invalidObject);
	bool ScheduleDelayedAction(const ActionSignal &signal, std::size_t i, float delaySeconds,
	                           std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerCameraAndCheckpoints(
	    const TriggerActionBatch &batch,
	    const std::map<SceneObjectId, DirectX::XMFLOAT3> &checkpointPositions,
	    bool changingCamera, std::string &error, SceneObjectId *invalidObject);
	bool CollectSignalActions(TriggerActionBatch &batch, const ActionSignal &signal,
	    const std::vector<TriggerAction> &actions, std::size_t firstAction, std::size_t endAction,
	    const TriggerFrameInput &frame, std::span<const std::string_view> interactionActions,
	    std::string &error, SceneObjectId *invalidObject);
	bool CollectTriggerOperations(TriggerActionBatch &batch, const TriggerFrameInput &frame,
	    std::span<const std::string_view> interactionActions, std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerActivity(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerSceneChanges(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerRespawns(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject, std::map<SceneObjectId, DirectX::XMFLOAT3> &respawnPositions);
	bool ApplyTriggerPlayback(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerEffects(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject);
	bool ApplyTriggerLaunches(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject, const std::map<SceneObjectId, DirectX::XMFLOAT3> &respawnPositions);
	bool ApplyTriggerClips(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject);

	bool ApplyTriggerActions(std::string &error,
	                         SceneObjectId *invalidObject,
	                         const TriggerFrameInput &frame);

	// 検証と実行開始は新規状態を構築し、実行中の編集では既存状態を引き継ぐ。
	enum class ConfigureMode { FRESH_STATE, KEEP_STATE, KEEP_STATE_DEFER_TRIGGERS };

	/// <summary>
	/// 開始または有効設定の変更を、作業シーンで検証してから確定する
	/// </summary>
	/// <param name="working">呼び出し元が用意する使い捨ての作業シーン</param>
	/// <param name="error">失敗理由</param>
	/// <param name="fallbackPose">Primaryがない場合の固定姿勢</param>
	/// <param name="invalidObject">問題のIDの出力先</param>
	/// <param name="mode">開始時か、実行状態を引き継ぐか。Trigger更新の延期は引き継ぎ時に限る</param>
	/// <returns>true:確定成功 false:検証失敗。現在のシーンと実行状態は保持する</returns>
	struct ConfiguredScene;
	bool PrepareConfigureOrbits(Scene &working, ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject);
	bool PrepareConfigureFollowPoses(Scene &working, const ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject);
	bool ValidateConfigureScene(Scene &working, bool preserve, const CameraPose &fallbackPose, std::string &error, SceneObjectId *invalidObject);
	bool PrepareConfigureCharacter(const Scene &working, ConfiguredScene &state,
	                               SceneObjectId id, const SceneObject &object,
	                               bool preserve, std::string &error, SceneObjectId *invalidObject);
	bool PrepareConfigureCharacters(const Scene &working, ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject);
	bool PrepareConfigureCameras(Scene &working, ConfiguredScene &state, bool preserve, const CameraPose &fallbackPose, std::string &error, SceneObjectId *invalidObject);
	bool PrepareConfigureSystems(Scene &working, ConfiguredScene &state, bool preserve, bool deferTriggerUpdate, std::string &error, SceneObjectId *invalidObject);
	void CommitConfiguration(Scene &working, ConfiguredScene &state, bool preserve, const CameraPose &fallbackPose);

	bool Configure(Scene &working, std::string &error,
	               const CameraPose &fallbackPose, SceneObjectId *invalidObject,
	               ConfigureMode mode);

	/// <summary>
	/// Trigger操作の瞬間移動をまとめて検証し、衝突・追従・接触を同期する
	/// </summary>
	/// <param name="positions">移動対象と移動後のワールド位置</param>
	/// <param name="error">失敗理由</param>
	/// <param name="invalidObject">問題のIDの出力先</param>
	/// <returns>true:確定成功 false:配置や実行状態が無効。失敗時は全状態を保持する</returns>
	bool
	ApplyTeleports(const std::map<SceneObjectId, DirectX::XMFLOAT3> &positions,
	               std::string &error, SceneObjectId *invalidObject);

	bool CanApplyScriptChangesWithoutSync(const Scene &candidate, bool startOnly,
	                                      std::optional<CameraPose> &updatedPose) const;

	/// <summary>
	/// スクリプトの状態と候補の変更を実行し、物理・追従・接触をまとめて検証する
	/// </summary>
	/// <param name="seconds">ゲーム時間</param>
	/// <param name="input">共通ゲーム入力</param>
	/// <param name="startOnly">true:startだけ実行する</param>
	/// <param name="error">失敗理由</param>
	/// <param name="invalidObject">問題の物体ID</param>
	/// <param name="actions">今回の名前付き入力。更新時だけLuaのinput.actionsへ渡す</param>
	/// <param name="viewport">ゲーム内UIの消費を反映した描画寸法とポインター状態</param>
	/// <returns>true:成功 false:スクリプトまたは変更後の配置が無効</returns>
	enum class ScriptPhase { START, FRAME };

	bool ApplyScripts(float seconds, const CharacterInput &input,
	                  ScriptPhase phase, std::string &error,
	                  SceneObjectId *invalidObject,
	                  std::span<const GameActionState> actions = {},
	                  const UIInput *viewport = nullptr);

	bool ResetMovedFollowCameras(const Scene &working, SceneSimulation &next,
	                             std::string &error) const;

	bool CollectTeleportedObjects(const Scene &after, std::span<const SceneObjectId> transformed,
	                             std::set<SceneObjectId> &teleported, std::string &error) const;

	void RemapTriggerHistory(const Scene &working, SceneSimulation &next) const;

	/// <summary>
	/// 物体変更後の最終状態を検証し、瞬間的に動かした枝の速度・追従・接触を同期する
	/// </summary>
	/// <param name="candidate">全変更を含む候補</param>
	/// <param name="transformed">明示的に変形した物体</param>
	/// <param name="error">失敗理由</param>
	/// <param name="invalidObject">問題の物体ID</param>
	/// <param name="generated">指定時は今回のEnter/Exitを返す</param>
	/// <returns>true:確定成功 false:階層・物理・カメラ・コンポーネントが無効。失敗時は現在の状態を保持する</returns>
	bool
	SynchronizeSceneChanges(const Scene &candidate,
	                        std::span<const SceneObjectId> transformed,
	                        std::string &error, SceneObjectId *invalidObject,
	                        std::vector<TriggerEvent> *generated = nullptr);

	Scene scene_;
	std::string sharedScriptData_ = "{}";
	CollisionWorld world_;
	TriggerWorld triggers_;
	CollisionEvents collisions_;
	std::map<SceneObjectId, CharacterController> controllers_;
	SceneMotion motion_;
	SceneAnimations animations_;
	SceneParticles particles_;
	SceneAnimators animators_;
	ResourceLoaders resourceLoaders_;
	DirectX::XMFLOAT3 rigidBodyGravity_{0, -9.8f, 0};
	ScenePhysics physics_;
	SceneScripts scripts_;
	SceneUI ui_;
	SceneObjectId character_ = 0, camera_ = 0;
	std::vector<SceneObjectId> updateOrder_;
	// 追従の補間状態はワールド座標で保持し、シーンにはローカル変形を反映する。
	std::map<SceneObjectId, CameraPose> followPoses_;
	std::map<SceneObjectId, FollowCameraOrbit> orbitStates_;
	std::map<SceneObjectId, DirectX::XMFLOAT3> spawns_;
	std::uint64_t respawnCount_ = 0;

	/// <summary>
	/// 切り替え開始時の描画姿勢と、シミュレーションで経過した時間
	/// </summary>
	struct CameraTransition {
		CameraPose from;
		double duration = 0, elapsed = 0;
	};

	CameraPose pose_{};
	std::optional<CameraTransition> cameraTransition_;
	bool AdvanceCameraTransition(float seconds, std::optional<CameraTransition> &transition,
	                             CameraPose &pose) const;
	CameraPose fallbackPose_{};
	CameraSettings cameraSettings_{};
	bool playing_ = false;
	std::vector<TriggerEvent> frameEvents_;
	std::vector<SceneAudioAction> audioActions_;
	std::uint64_t audioRevision_ = 0;
	/// <summary>
	/// タイムラインを先頭から再生し、最初の値を即座に反映する
	/// </summary>
	void ApplyClipPauses(const std::map<SceneObjectId, bool> &pauses);
	bool PlayAnimationClip(SceneObjectId id, std::string &error,
	                       bool queueStartMarkers = true);

	/// <summary>
	/// クリップ内の再生位置と一時停止状態
	/// </summary>
	struct AnimationClipPlayback {
		double seconds = 0;
		bool paused = false;
	};

	/// <summary>
	/// クリップを進め、マーカーと完了のイベントを時刻順に追加する
	/// </summary>
	static bool AdvanceAnimationClips(Scene &scene, float seconds,
	                                  std::map<SceneObjectId, AnimationClipPlayback> &clips,
	                                  std::vector<ActionSignal> &signals,
	                                  std::string &error);
	static void QueueClipMarkers(const SceneObject &object, SceneObjectId id,
	                             double previous, double current,
	                             std::vector<ActionSignal> &signals);
	static bool QueueWrappedClipMarkers(const SceneObject &object, SceneObjectId id,
	                                    double previous, double elapsed, double current,
	                                    std::vector<ActionSignal> &signals, std::string &error);

	std::map<SceneObjectId, AnimationClipPlayback> animationClips_;
	std::vector<ActionSignal> pendingActionSignals_;
	std::vector<DelayedTriggerAction> delayedActions_;
	std::set<std::pair<SceneObjectId, std::size_t>> firedActions_,
	    occupiedActions_;
	std::string lastUpdateError_;

	struct SceneRestartRequest {};

	struct SceneLoadRequest {
		std::filesystem::path path;
		std::string arrivalTag;
	};

	// 次回更新で、現在のシーンをやり直すか、指定したシーンへ移動する。
	std::optional<std::variant<SceneRestartRequest, SceneLoadRequest>> pendingScene_;
	// 遷移先の読み込みから開始までの間に失敗したときに値を持つ。
	std::optional<FailedSceneDestination> failedDestination_;
	struct SceneOrigin {
		// 到着位置を反映済みで、Lua開始処理とシミュレーションを実行する前の状態。
		std::shared_ptr<const Scene> snapshot;
		std::shared_ptr<const std::filesystem::path> path;
	};
	SceneOrigin origin_;
	bool quitRequested_ = false;
	bool gamePaused_ = false;
	std::uint64_t sceneRevision_ = 0;
};
