#include "scene/SceneSerializer.h"
#include "scene/EmbeddedSceneDocument.h"
#include "SceneRigidBodySerializer.h"
#include "SceneScriptSerializer.h"
#include "SceneTriggerActionsSerializer.h"
#include "SceneUISerializer.h"
#include "SceneAnimationClipSerializer.h"

#include "core/Logger.h"
#include "math/MathUtils.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneObjectReferences.h"

#include <algorithm>
#include <array>
#include <cmath>

#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <ostream>
#include <ranges>
#include <set>
#include <streambuf>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using Json = nlohmann::json;

Json WriteShadows(const ShadowSettings &shadow) {
	return {{"enabled", shadow.enabled},
	        {"resolution", shadow.resolution},
	        {"extent", shadow.extent},
	        {"strength", shadow.strength},
	        {"bias", shadow.bias},
	        {"normalBias", shadow.normalBias}};
}

ShadowSettings ReadShadows(const Json &shadow) {
	const auto &resolution = shadow.at("resolution");
	if (!resolution.is_number_integer() ||
	    std::ranges::none_of(ShadowSettings::kResolutions,
	                         [&](int size) { return resolution == size; })) {
		throw std::runtime_error("シーンの影解像度が無効です。");
	}

	return {shadow.at("enabled").get<bool>(), resolution.get<int>(),
	        shadow.at("extent").get<float>(), shadow.at("strength").get<float>(),
	        shadow.at("bias").get<float>(), shadow.at("normalBias").get<float>()};
}

/// <summary>
/// 3成分の値をJSON配列に変換する
/// </summary>
/// <param name="value">変換する値</param>
/// <returns>x・y・zの順に並べたJSON配列</returns>
Json ToJson(const DirectX::XMFLOAT3 &value) {
	return Json::array({value.x, value.y, value.z});
}

/// <summary>
/// クォータニオンをJSON配列に変換する
/// </summary>
/// <param name="value">変換する回転</param>
/// <returns>x・y・z・wの順に並べたJSON配列</returns>
Json ToJson(const DirectX::XMFLOAT4 &value) {
	return Json::array({value.x, value.y, value.z, value.w});
}

/// <summary>
/// JSON配列からUV用の有限な2成分を読み込む
/// </summary>
/// <param name="value">数値を2つ持つJSON配列</param>
/// <returns>UVの横・縦の順に並べた値</returns>
std::array<float, 2> ReadFloat2(const Json &value) {
	if (!value.is_array() || value.size() != 2 || !value.at(0).is_number() ||
	    !value.at(1).is_number()) {
		throw std::runtime_error("UVには数値2成分の配列が必要です。");
	}

	const std::array<float, 2> result{value.at(0).get<float>(),
	                                  value.at(1).get<float>()};

	if (!std::isfinite(result[0]) || !std::isfinite(result[1])) {
		throw std::runtime_error("UVの値がfloatの有効範囲を超えています。");
	}

	return result;
}

/// <summary>
/// JSON配列から3成分の値を読み込む
/// </summary>
/// <param name="value">数値を3つ持つJSON配列</param>
/// <returns>読み込んだ値</returns>
DirectX::XMFLOAT3 ReadFloat3(const Json &value) {
	if (!value.is_array() || value.size() != 3) {
		throw std::runtime_error("Transformの値には要素数3の配列が必要です。");
	}

	if (!std::ranges::all_of(value, &Json::is_number))
		throw std::runtime_error("Transformの配列に数値以外が含まれています。");

	const DirectX::XMFLOAT3 result{
	    value.at(0).get<float>(),
	    value.at(1).get<float>(),
	    value.at(2).get<float>(),
	};

	if (!MathUtils::IsFinite(result)) {
		throw std::runtime_error(
		    "Transformの値がfloatの有効範囲を超えています。");
	}

	return result;
}

/// <summary>
/// JSON配列から回転クォータニオンを読み込んで正規化する
/// </summary>
/// <param name="value">数値を4つ持つJSON配列</param>
/// <returns>読み込んだ単位クォータニオン</returns>
DirectX::XMFLOAT4 ReadRotation(const Json &value) {
	if (!value.is_array() || value.size() != 4) {
		throw std::runtime_error("回転には要素数4の配列が必要です。");
	}

	if (!std::ranges::all_of(value, &Json::is_number))
		throw std::runtime_error("回転の配列に数値以外が含まれています。");

	const DirectX::XMFLOAT4 rotation{
	    value.at(0).get<float>(),
	    value.at(1).get<float>(),
	    value.at(2).get<float>(),
	    value.at(3).get<float>(),
	};

	DirectX::XMFLOAT4 normalized;

	if (!TransformUtils::TryNormalizeRotation(rotation, normalized)) {
		throw std::runtime_error("回転クォータニオンが無効です。");
	}

	return normalized;
}

/// <summary>
/// 画像または材質のスロット割り当てを読み込み、スロット番号順に整える
/// </summary>
/// <param name="bindings">スロット番号と参照パスの配列</param>
/// <returns>読み込んだ割り当て。JSONの形式が無効な場合は例外</returns>
MaterialSlotBindings ReadBindings(const Json &bindings) {
	if (!bindings.is_array()) {
		throw std::runtime_error("画像の割り当て配列が無効です。");
	}

	MaterialSlotBindings result;
	result.slots.reserve(bindings.size());

	for (const auto &binding : bindings) {
		const auto &slot = binding.at("slot");
		if (!slot.is_number_unsigned() ||
		    slot.get<std::uint64_t>() > UINT32_MAX) {
			throw std::runtime_error(
			    "画像スロットの番号が無効です。");
		}

		auto path = PathUtils::FromUtf8(binding.at("path").get<std::string>());

		result.slots.emplace_back(slot.get<std::uint32_t>(), std::move(path));
	}

	std::sort(result.slots.begin(), result.slots.end(),
	          [](const auto &a, const auto &b) { return a.first < b.first; });
	return result;
}

enum class SceneDocumentKind { SCENE, PREFAB_BASELINE };

/// シーンJSONを検証し、成功時だけ現在のシーンを置き換える。
void ApplySceneDocument(Scene &scene, const Json &document,
                        const std::filesystem::path &projectRoot = {},
                        SceneDocumentKind kind = SceneDocumentKind::SCENE);

bool WithSceneDiagnostics(std::string_view operation, std::string *error,
                          auto process) {
	if (error)
		error->clear();
	try {
		process();
		return true;
	} catch (const std::exception &failure) {
		if (error)
			*error = failure.what();
		Logger::Error(std::format("SceneSerializer::{}: {}", operation, failure.what()));
		return false;
	}
}

constexpr std::wstring_view kProjectReference = L"@project";
constexpr auto kSceneFormat = "EngineScene";
constexpr auto kProjectRootField = "projectRoot";

// プロジェクト配下のパスだけを相対化する。空の結果は変換できないことを表す。
std::filesystem::path TryProjectRelativePath(const std::filesystem::path &root,
                                             const std::filesystem::path &path) {
	try {
		return PathUtils::RelativeInside(root, path);
	} catch (const std::runtime_error &) {
		return {};
	}
}

std::filesystem::path SceneFileDirectory(const std::filesystem::path &filePath) {
	return std::filesystem::weakly_canonical(
	    PathUtils::ResolveFromExecutable(filePath).parent_path());
}

// シーンファイルを基準に、素材参照の復元に使うプロジェクトルートを解決する。
std::filesystem::path ResolveSceneProjectRoot(
    const Json &document, const std::filesystem::path &filePath) {
	const auto rootField = document.find(kProjectRootField);
	if (rootField == document.end()) {
		return {};
	}
	if (!rootField->is_string()) {
		throw std::runtime_error("The scene project root must be a string.");
	}

	const auto relativeRoot = PathUtils::FromUtf8(rootField->get<std::string>());
	if (filePath.empty() || relativeRoot.empty() ||
	    !std::ranges::all_of(relativeRoot, [](const auto &part) {
		    return part == L"." || part == L"..";
	    })) {
		throw std::runtime_error("The scene has an invalid project root.");
	}

	return std::filesystem::canonical(SceneFileDirectory(filePath) / relativeRoot);
}

const Json &RequireSceneObjects(const Json &document) {
	const auto objects = document.find("objects");
	if (objects == document.end() || !objects->is_array()) {
		throw std::runtime_error("objectsには配列が必要です。");
	}
	return *objects;
}

void ReadPrefabBaseline(Scene &scene, std::string_view text) {
	ApplySceneDocument(scene, Json::parse(text), {}, SceneDocumentKind::PREFAB_BASELINE);
}

void RewritePrefabLinkReferences(PrefabLinkComponent &link, const auto &rewrite) {
	link.asset = rewrite(link.asset);
	Scene baseline;
	ReadPrefabBaseline(baseline, link.baseline);

	SceneAssetReferences::Rewrite(baseline, rewrite);
	if (!SceneSerializer::Serialize(baseline, link.baseline)) {
		throw std::runtime_error("Could not serialize the Prefab baseline.");
	}
}

// @project は相対パスの最初の要素としてだけ解釈する。
bool IsProjectReference(const std::filesystem::path &path) {
	return !path.empty() && !path.has_root_path() &&
	       *path.begin() == kProjectReference;
}

std::filesystem::path EncodeProjectReference(const std::filesystem::path &path,
                                             const std::filesystem::path &root) {
	const auto absolute = PathUtils::ResolveFromExecutable(path);
	const auto canonical = std::filesystem::weakly_canonical(absolute);
	const auto relative = TryProjectRelativePath(root, canonical);
	if (!relative.empty()) {
		return std::filesystem::path(kProjectReference) / relative;
	}
	// プロジェクト外の実パスが @project で始まる場合は、絶対パスで記録して区別する。
	return IsProjectReference(path) ? absolute : path;
}

std::filesystem::path DecodeProjectReference(const std::filesystem::path &path,
                                             const std::filesystem::path &projectRoot) {
	if (!IsProjectReference(path)) {
		return path;
	}

	std::filesystem::path relative;

	for (auto part = std::next(path.begin()); part != path.end(); ++part) {
		if (!PathUtils::IsValidFileName(*part)) {
			throw std::runtime_error("Invalid project asset reference.");
		}

		relative /= *part;
	}

	if (relative.empty()) {
		throw std::runtime_error("Missing project asset path.");
	}

	const auto resolved =
	    std::filesystem::weakly_canonical(projectRoot / relative);
	if (TryProjectRelativePath(projectRoot, resolved).empty()) {
		throw std::runtime_error("A project asset is outside the project.");
	}

	return resolved;
}

// シーンとPrefabの基準データで同じ素材パスの変換結果を再利用する。
void RewriteProjectReferences(Scene &scene, const auto &resolve) {
	std::map<std::filesystem::path, std::filesystem::path> rewrittenPaths;
	const std::function<std::filesystem::path(const std::filesystem::path &)> rewrite =
	    [&](const std::filesystem::path &path) {
		    if (const auto found = rewrittenPaths.find(path); found != rewrittenPaths.end()) {
			    return found->second;
		    }
		    const auto inserted = rewrittenPaths.emplace(path, resolve(path));
		    return inserted.first->second;
	    };
	for (const auto id : scene.GetObjects() | std::views::keys) {
		auto &object = *scene.FindObject(id);
		SceneAssetReferences::Rewrite(object, rewrite);
		if (object.prefabLink && !object.prefabLink->asset.empty())
			RewritePrefabLinkReferences(*object.prefabLink, rewrite);
	}
}

Json WritePrefabLink(const PrefabLinkComponent &link) {
	Json mappings = Json::array();

	for (const auto &[source, instance] : link.objects) {
		mappings.push_back(
		    {{"source", source}, {"instance", instance}});
	}

	return {
	    {"root", link.root},
	    {"source", link.source},
	    {"asset", PathUtils::ToUtf8(link.asset)},
	    {"baseline", link.baseline},
	    {"objects", std::move(mappings)}};
}

PrefabLinkComponent ReadPrefabLink(const Json &value) {
	if (!value.at("root").is_number_unsigned() ||
	    !value.at("source").is_number_unsigned() ||
	    !value.at("asset").is_string() ||
	    !value.at("baseline").is_string() ||
	    !value.at("objects").is_array()) {
		throw std::runtime_error("Prefab link fields are invalid.");
	}
	PrefabLinkComponent link;
	link.root = value.at("root").get<SceneObjectId>();
	link.source = value.at("source").get<SceneObjectId>();
	link.asset =
	    PathUtils::FromUtf8(value.at("asset").get<std::string>());
	link.baseline = value.at("baseline").get<std::string>();

	for (const auto &entry : value.at("objects")) {
		if (!entry.at("source").is_number_unsigned() ||
		    !entry.at("instance").is_number_unsigned()) {
			throw std::runtime_error(
			    "Prefab source map is invalid.");
		}

		link.objects.emplace_back(
		    entry.at("source").get<SceneObjectId>(),
		    entry.at("instance").get<SceneObjectId>());
	}

	std::ranges::sort(link.objects);
	const auto duplicate = std::ranges::adjacent_find(link.objects, [](const auto &a, const auto &b) {
		return a.first == b.first;
	});
	if (duplicate != link.objects.end())
		throw std::runtime_error("Prefab source map is invalid.");

	return link;
}

/// <summary>
/// Prefabの根・元ID・保存済み対応表と、再帰を含まない基準シーンを検証する
/// </summary>
/// <param name="link">保存または読み込むプレハブ参照</param>
void ValidatePrefabRoot(const PrefabLinkComponent &link) {
	if (!PathUtils::HasTypedJsonExtension(link.asset, ".prefab") ||
	    (link.asset.has_root_path() && !link.asset.is_absolute())) {
		throw std::runtime_error("Prefab asset path is invalid.");
	}
	Scene original;
	ReadPrefabBaseline(original, link.baseline);
	const auto *root = original.FindObject(link.source);
	if (!root || root->GetParentId() != 0 ||
	    original.GetObjects().size() != link.objects.size()) {
		throw std::runtime_error(
		    "Prefab baseline or source map is invalid.");
	}
	std::vector<SceneObjectId> ids;
	ids.reserve(original.GetObjects().size());
	// 読み込み済みの階層は循環と不在の親を含まない。根が一つなら全物体がその下にある。
	for (const auto &[id, object] : original.GetObjects()) {
		if (id != link.source && object.GetParentId() == 0)
			throw std::runtime_error("Prefab baseline must be one hierarchy.");
		ids.push_back(id);
	}

	for (const auto &[source, value] : original.GetObjects()) {
		if (!link.ContainsSource(source) ||
		    SceneObjectReferences::HasExternal(value, ids)) {
			throw std::runtime_error(
			    "Prefab baseline contains an external reference.");
		}
	}
}

void ValidatePrefabLinks(const Scene &scene) {
	std::map<SceneObjectId, std::set<SceneObjectId>> members;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.prefabLink) {
			continue;
		}

		const auto &link = *object.prefabLink;

		if (!link.IsValid()) {
			throw std::runtime_error("Prefab link data is invalid.");
		}

		if (!members[link.root].insert(link.source).second) {
			throw std::runtime_error(
			    "Prefab source IDs must be unique within an instance.");
		}

		const auto *owner = scene.FindObject(link.root);
		if (!owner || !owner->prefabLink ||
		    owner->prefabLink->root != link.root ||
		    owner->prefabLink->asset.empty() ||
		    owner->prefabLink->GetInstance(link.source) != id) {
			throw std::runtime_error(
			    "Prefab member does not match its owning root.");
		}
		if (id != link.root) {
			if (!link.asset.empty() || !link.baseline.empty() ||
			    !link.objects.empty()) {
				throw std::runtime_error(
				    "Only a Prefab root may store its baseline.");
			}

			continue;
		}

		ValidatePrefabRoot(link);
	}
}

} // namespace

namespace {
void ValidateWorldTransformsAndColliders(const Scene &scene) {
	SceneHierarchy::WorldTransforms transforms;
	SceneHierarchy::EvaluationError error;
	if (!SceneHierarchy::BuildWorldTransforms(scene, transforms, nullptr, &error)) {
		throw std::runtime_error(error.message);
	}

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.collider)
			continue;

		AxisAlignedBox bounds;
		if (!ColliderUtils::GetWorldBounds(*object.collider, transforms.at(id).matrix, bounds)) {
			throw std::runtime_error(std::format(
			    "親子合成後のコライダー形状が無効です。物体ID: {}", id));
		}
	}
}

void ValidateGameplayComponents(const SceneObject &object, SceneObjectId id) {
	const auto validate = [id](const auto &component, std::string_view name) {
		if (component && !component->IsValid()) {
			throw std::runtime_error(
			    std::format("{} の設定が無効です。物体ID: {}", name, id));
		}
	};

	validate(object.camera, "Camera");
	validate(object.character, "Character Controller");
	validate(object.followCamera, "Follow Camera");
	validate(object.respawn, "Respawn");
	validate(object.triggerActions, "Trigger Actions");
	validate(object.pointLight, "Point Light");
	validate(object.spotLight, "Spot Light");
	validate(object.directionalLight, "Directional Light");
	validate(object.motionPath, "Motion Path");
	validate(object.transformAnimation, "Transform Animation");
	validate(object.script, "Lua Script");
	validate(object.animator, "Animator");
	validate(object.particleEmitter, "Particle Emitter");
	validate(object.audioSource, "Audio Source");
}

Json WriteCamera(const CameraComponent &v) {
	return {
	    {"primary", v.primary},
	    {"verticalFovDegrees", v.settings.verticalFovDegrees},
	    {"nearClip", v.settings.nearClip},
	    {"farClip", v.settings.farClip}};
}

CameraComponent ReadCamera(const Json &v) {
	for (const auto *key :
	     {"verticalFovDegrees", "nearClip", "farClip"}) {
		if (!v.at(key).is_number()) {
			throw std::runtime_error(
			    "カメラの描画設定には数値が必要です。");
		}
	}

	return CameraComponent{
	    v.at("primary").get<bool>(),
	    CameraSettings{v.at("verticalFovDegrees").get<float>(),
	                   v.at("nearClip").get<float>(),
	                   v.at("farClip").get<float>()}};
}

Json WriteFollowCamera(const FollowCameraSettings &v) {
	return {
	    {"target", v.target},
	    {"offset", ToJson(v.offset)},
	    {"lookOffset", ToJson(v.lookOffset)},
	    {"smoothing", v.smoothing},
	    {"avoidObstacles", v.avoidObstacles},
	    {"clearance", v.clearance},
	    {"orbit",
	     {{"enabled", v.orbit.enabled},
	      {"mouseSensitivity", v.orbit.mouseSensitivity},
	      {"stickSpeed", v.orbit.stickSpeed},
	      {"zoomSensitivity", v.orbit.zoomSensitivity},
	      {"minimumPitch", v.orbit.minimumPitch},
	      {"maximumPitch", v.orbit.maximumPitch},
	      {"minimumDistance", v.orbit.minimumDistance},
	      {"maximumDistance", v.orbit.maximumDistance}}}};
}

FollowCameraSettings ReadFollowCamera(const Json &v) {
	if (!v.at("target").is_number_unsigned() ||
	    !v.at("smoothing").is_number()) {
		throw std::runtime_error("追従カメラの設定が無効です。");
	}

	FollowCameraSettings settings{
	    v.at("target").get<SceneObjectId>(),
	    ReadFloat3(v.at("offset")), ReadFloat3(v.at("lookOffset")),
	    v.at("smoothing").get<float>()};
	if (!v.at("avoidObstacles").is_boolean() ||
	    !v.at("clearance").is_number()) {
		throw std::runtime_error(
		    "追従カメラの障害物回避設定が無効です。");
	}

	settings.avoidObstacles =
	    v.at("avoidObstacles").get<bool>();
	settings.clearance =
	    v.at("clearance").get<float>();

	const auto &orbit = v.at("orbit");

	if (!orbit.at("enabled").is_boolean()) {
		throw std::runtime_error(
		    "Orbit Cameraの有効設定が無効です。");
	}

	for (const auto *field :
	     {"mouseSensitivity", "stickSpeed", "zoomSensitivity",
	      "minimumPitch", "maximumPitch", "minimumDistance",
	      "maximumDistance"}) {
		if (!orbit.at(field).is_number()) {
			throw std::runtime_error(
			    "Orbit Cameraの設定には数値が必要です。");
		}
	}
	settings.orbit = {
	    orbit.at("enabled").get<bool>(),
	    orbit.at("mouseSensitivity").get<float>(),
	    orbit.at("stickSpeed").get<float>(),
	    orbit.at("zoomSensitivity").get<float>(),
	    orbit.at("minimumPitch").get<float>(),
	    orbit.at("maximumPitch").get<float>(),
	    orbit.at("minimumDistance").get<float>(),
	    orbit.at("maximumDistance").get<float>()};
	return settings;
}

Json WriteCharacter(const CharacterSettings &v) {
	Json encoded{
	    {"moveSpeed", v.moveSpeed},
	    {"jumpSpeed", v.jumpSpeed},
	    {"gravity", v.gravity},
	    {"terminalSpeed", v.terminalSpeed},
	    {"coyoteTime", v.coyoteTime},
	    {"jumpBufferTime", v.jumpBufferTime},
	    {"groundSnapDistance", v.groundSnapDistance},
	    {"stepHeight", v.stepHeight},
	    {"inputEnabled", v.inputEnabled},
	    {"gravityDirection", v.gravityDirection}};
	if (v.preferredInputTarget)
		encoded["preferredInputTarget"] = true;
	return encoded;
}

CharacterSettings ReadCharacter(const Json &v) {
	for (const auto *key :
	     {"moveSpeed", "jumpSpeed", "gravity", "terminalSpeed"}) {
		if (!v.at(key).is_number()) {
			throw std::runtime_error(
			    "移動設定には数値が必要です。");
		}
	}

	CharacterSettings settings{v.at("moveSpeed").get<float>(),
	                      v.at("jumpSpeed").get<float>(),
	                      v.at("gravity").get<float>(),
	                      v.at("terminalSpeed").get<float>()};

	if (!v.at("coyoteTime").is_number() ||
	    !v.at("jumpBufferTime").is_number()) {
		throw std::runtime_error(
		    "ジャンプ猶予には数値が必要です。");
	}

	settings.coyoteTime =
	    v.at("coyoteTime").get<float>();
	settings.jumpBufferTime =
	    v.at("jumpBufferTime").get<float>();

	if (!v.at("groundSnapDistance").is_number())
		throw std::runtime_error(
		    "Character ground snap distance is invalid.");
	settings.groundSnapDistance =
	    v.at("groundSnapDistance").get<float>();

	if (!v.at("stepHeight").is_number())
		throw std::runtime_error(
		    "Character step height is invalid.");
	settings.stepHeight =
	    v.at("stepHeight").get<float>();

	settings.inputEnabled = v.at("inputEnabled").get<bool>();
	const auto direction = ReadFloat3(v.at("gravityDirection"));
	settings.gravityDirection = {direction.x, direction.y, direction.z};
	settings.preferredInputTarget = v.value("preferredInputTarget", false);
	return settings;
}

Json WriteRespawn(const RespawnSettings &v) {
	return {
	    {"threshold", v.threshold},
	    {"axis", v.axis == RespawnSettings::Axis::X ? "X"
	        : v.axis == RespawnSettings::Axis::Z ? "Z" : "Y"},
	    {"whenAbove", v.whenAbove},
	    {"useStartPosition", v.useStartPosition},
	    {"position", ToJson(v.position)}};
}

RespawnSettings ReadRespawn(const Json &v) {
	const auto &threshold = v.at("threshold");
	if (!threshold.is_number()) {
		throw std::runtime_error("落下高度には数値が必要です。");
	}

	RespawnSettings settings{threshold.get<float>(),
	                    v.at("useStartPosition").get<bool>(),
	                    ReadFloat3(v.at("position"))};
	const auto axis = v.at("axis").get<std::string>();
	if (axis == "X")
		settings.axis = RespawnSettings::Axis::X;
	else if (axis == "Z")
		settings.axis = RespawnSettings::Axis::Z;
	else if (axis != "Y")
		throw std::runtime_error("Invalid respawn axis.");
	settings.whenAbove = v.at("whenAbove").get<bool>();
	return settings;
}

Json WriteAnimator(const AnimatorComponent &a) {
	return {{"clip", a.clip},
	                              {"speed", a.speed},
	                              {"loop", a.loop},
	                              {"playOnStart", a.playOnStart}};
}

AnimatorComponent ReadAnimator(const Json &v) {
	if (!v.is_object() || !v.at("clip").is_string() ||
	    !v.at("speed").is_number() || !v.at("loop").is_boolean() ||
	    !v.at("playOnStart").is_boolean())
		throw std::runtime_error(
		    "Animator requires a clip name, numeric speed and "
		    "boolean flags.");
	return AnimatorComponent{
	    v.at("clip").get<std::string>(), v.at("speed").get<float>(),
	    v.at("loop").get<bool>(), v.at("playOnStart").get<bool>()};
}

Json WriteParticleEmitter(const ParticleEmitterComponent &p) {
	return {
	    {"playOnStart", p.playOnStart},
	    {"loop", p.loop},
	    {"localSpace", p.localSpace},
	    {"additive", p.additive},
	    {"texture", PathUtils::ToUtf8(p.texture)},
	    {"seed", p.seed},
	    {"maxParticles", p.maxParticles},
	    {"burst", p.burst},
	    {"duration", p.duration},
	    {"rate", p.rate},
	    {"lifetime", {p.lifetimeMin, p.lifetimeMax}},
	    {"speed", {p.speedMin, p.speedMax}},
	    {"radius", p.radius},
	    {"coneDegrees", p.coneDegrees},
	    {"size", {p.sizeStart, p.sizeEnd}},
	    {"rotationSpeed", p.rotationSpeed},
	    {"gravity", ToJson(p.gravity)},
	    {"colorStart", p.colorStart},
	    {"colorEnd", p.colorEnd}};
}

std::array<float, 4> ReadParticleColor(const Json &color) {
	if (!color.is_array() || color.size() != 4)
		throw std::runtime_error("Particle colors need four channels.");

	std::array<float, 4> channels;
	for (std::size_t c = 0; c < channels.size(); ++c) {
		if (!color[c].is_number())
			throw std::runtime_error("Particle colors must use numbers.");
		channels[c] = color[c].get<float>();
	}
	return channels;
}

ParticleEmitterComponent ReadParticleEmitter(const Json &v) {
	ParticleEmitterComponent p;
	for (auto field :
	     {"playOnStart", "loop", "localSpace", "additive"})
		if (!v.at(field).is_boolean())
			throw std::runtime_error(
			    "Particle flags must be boolean.");
	for (auto field : {"maxParticles", "burst", "seed"})
		if (!v.at(field).is_number_integer())
			throw std::runtime_error(
			    "Particle counts and seed must be integers.");
	if (v.at("maxParticles") < 1 || v.at("maxParticles") > 4096 ||
	    v.at("burst") < 0 || v.at("burst") > 4096 ||
	    v.at("seed") < 0 ||
	    v.at("seed") > (std::numeric_limits<std::uint32_t>::max)())
		throw std::runtime_error(
		    "Particle count or seed is out of range.");
	p.playOnStart = v.at("playOnStart").get<bool>();
	p.loop = v.at("loop").get<bool>();
	p.localSpace = v.at("localSpace").get<bool>();
	p.additive = v.at("additive").get<bool>();
	p.texture =
	    PathUtils::FromUtf8(v.at("texture").get<std::string>());
	p.seed = v.at("seed").get<std::uint32_t>();
	p.maxParticles = v.at("maxParticles").get<int>();
	p.burst = v.at("burst").get<int>();
	const auto number = [&](const char *field) {
		if (!v.at(field).is_number())
			throw std::runtime_error(
			    "Particle settings must use numbers.");
		return v.at(field).get<float>();
	};
	p.duration = number("duration");
	p.rate = number("rate");
	p.radius = number("radius");
	p.coneDegrees = number("coneDegrees");
	p.rotationSpeed = number("rotationSpeed");
	p.gravity = ReadFloat3(v.at("gravity"));
	const auto lifetime = ReadFloat2(v.at("lifetime")),
	           speed = ReadFloat2(v.at("speed")),
	           size = ReadFloat2(v.at("size"));
	p.lifetimeMin = lifetime[0];
	p.lifetimeMax = lifetime[1];
	p.speedMin = speed[0];
	p.speedMax = speed[1];
	p.sizeStart = size[0];
	p.sizeEnd = size[1];

	p.colorStart = ReadParticleColor(v.at("colorStart"));
	p.colorEnd = ReadParticleColor(v.at("colorEnd"));

	return p;
}

Json WriteTransform(const Transform &transform) {
	return {{"translation", ToJson(transform.translation)},
	        {"rotation", ToJson(transform.rotation)},
	        {"scale", ToJson(transform.scale)}};
}

Transform ReadTransform(const Json &encoded) {
	Transform transform;
	transform.translation = ReadFloat3(encoded.at("translation"));
	transform.rotation = ReadRotation(encoded.at("rotation"));
	transform.scale = ReadFloat3(encoded.at("scale"));
	return transform;
}

template <class Mode>
const char *WritePlaybackMode(Mode mode) {
	return mode == Mode::ONCE ? "once" : mode == Mode::LOOP ? "loop" : "pingPong";
}

template <class Mode>
Mode ReadPlaybackMode(std::string_view name, const char *error) {
	if (name == "once")
		return Mode::ONCE;
	if (name == "loop")
		return Mode::LOOP;
	if (name == "pingPong")
		return Mode::PING_PONG;
	throw std::runtime_error(error);
}

Json WriteTransformAnimation(const TransformAnimationComponent &a) {
	auto keys = Json::array();
	for (const auto &key : a.keys) {
		auto encoded = WriteTransform(key.offset);
		encoded["seconds"] = key.seconds;
		keys.push_back(std::move(encoded));
	}
	return {
	    {"keys", std::move(keys)},
	    {"mode", WritePlaybackMode(a.mode)},
	    {"interpolation",
	     a.interpolation ==
	             TransformAnimationComponent::Interpolation::LINEAR
	         ? "linear"
	     : a.interpolation ==
	             TransformAnimationComponent::Interpolation::SMOOTH
	         ? "smooth"
	         : "step"},
	    {"speed", a.speed},
	    {"playOnStart", a.playOnStart}};
}

TransformAnimationComponent ReadTransformAnimation(const Json &value) {
	const auto &keys = value.at("keys");
	if (!keys.is_array() || keys.size() < 2 ||
	    keys.size() > TransformAnimationComponent::kMaximumKeys ||
	    !value.at("speed").is_number() ||
	    !value.at("playOnStart").is_boolean())
		throw std::runtime_error(
		    "Transform Animation fields are invalid.");
	TransformAnimationComponent animation;
	animation.keys.clear();

	for (const auto &key : keys) {
		if (!key.at("seconds").is_number())
			throw std::runtime_error(
			    "Animation key time must be a number.");
		TransformAnimationKey frame;
		frame.seconds = key.at("seconds").get<float>();
		frame.offset = ReadTransform(key);
		animation.keys.push_back(frame);
	}

	const auto mode = value.at("mode").get<std::string>(),
	           interpolation =
	               value.at("interpolation").get<std::string>();
	animation.mode = ReadPlaybackMode<TransformAnimationComponent::Mode>(mode, "Animation mode is invalid.");
	if (interpolation == "linear")
		animation.interpolation =
		    TransformAnimationComponent::Interpolation::LINEAR;
	else if (interpolation == "smooth")
		animation.interpolation =
		    TransformAnimationComponent::Interpolation::SMOOTH;
	else if (interpolation == "step")
		animation.interpolation =
		    TransformAnimationComponent::Interpolation::STEP;
	else
		throw std::runtime_error(
		    "Animation interpolation is invalid.");
	animation.speed = value.at("speed").get<float>();
	animation.playOnStart = value.at("playOnStart").get<bool>();
	return animation;
}

Json WriteMotionPath(const MotionPathComponent &path) {
	return {
	    {"points", path.points},
	    {"segmentSeconds", path.segmentSeconds},
	    {"waypointWaitSeconds", path.waypointWaitSeconds},
	    {"mode", WritePlaybackMode(path.mode)},
	    {"smooth", path.smooth},
	    {"playOnStart", path.playOnStart}};
}

MotionPathComponent ReadMotionPath(const Json &value) {
	const auto &points = value.at("points");
	if (!points.is_array() || points.size() < 2 ||
	    points.size() > MotionPathComponent::kMaximumPoints ||
	    !value.at("segmentSeconds").is_number() ||
	    !value.at("smooth").is_boolean() ||
	    !value.at("mode").is_string())
		throw std::runtime_error("Motion Path fields are invalid.");
	MotionPathComponent path;
	path.points.clear();

	for (const auto &point : points) {
		const auto p = ReadFloat3(point);
		path.points.push_back({p.x, p.y, p.z});
	}

	path.segmentSeconds = value.at("segmentSeconds").get<float>();

	if (!value.at("waypointWaitSeconds").is_number())
		throw std::runtime_error(
		    "Motion Path waypoint wait is invalid.");
	path.waypointWaitSeconds =
	    value.at("waypointWaitSeconds").get<float>();

	path.smooth = value.at("smooth").get<bool>();

	if (!value.at("playOnStart").is_boolean())
		throw std::runtime_error(
		    "Motion Path Play on Start is invalid.");
	path.playOnStart = value.at("playOnStart").get<bool>();

	const auto mode = value.at("mode").get<std::string>();
	path.mode = ReadPlaybackMode<MotionPathComponent::Mode>(mode, "Motion Path mode is invalid.");
	return path;
}

Json WriteBindings(const MaterialSlotBindings &bindings) {
	auto entries = Json::array();
	for (const auto &[slot, path] : bindings.slots) {
		entries.push_back({{"slot", slot}, {"path", PathUtils::ToUtf8(path)}});
	}
	return entries;
}

Json WriteMeshRenderer(const MeshRendererComponent &renderer) {
	Json result{
	    {"visible", renderer.visible},
	    {"textures", WriteBindings(renderer.textures)},
	    {"uvScale", renderer.uvScale},
	    {"uvOffset", renderer.uvOffset}};
	if (!renderer.materials.slots.empty())
		result["materials"] = WriteBindings(renderer.materials);
	return result;
}

MeshRendererComponent ReadMeshRenderer(const Json &value) {
	MeshRendererComponent renderer{
	    value.at("visible").get<bool>(), ReadBindings(value.at("textures"))};
	if (value.contains("materials"))
		renderer.materials = ReadBindings(value.at("materials"));
	renderer.uvScale = ReadFloat2(value.at("uvScale"));
	renderer.uvOffset = ReadFloat2(value.at("uvOffset"));
	return renderer;
}

Json WriteAudioSource(const AudioSourceComponent &v) {
	return {
	    {"clip", PathUtils::ToUtf8(v.clipPath)},
	    {"volume", v.volume},
	    {"loop", v.loop},
	    {"playOnStart", v.playOnStart},
	    {"spatial", v.spatial},
	    {"minDistance", v.minDistance},
	    {"maxDistance", v.maxDistance}};
}

AudioSourceComponent ReadAudioSource(const Json &v) {
	for (const auto *key : {"volume", "minDistance", "maxDistance"})
		if (!v.at(key).is_number())
			throw std::runtime_error(
			    "Audio Sourceの音量と距離には数値が必要です。");
	for (const auto *key : {"loop", "playOnStart", "spatial"})
		if (!v.at(key).is_boolean())
			throw std::runtime_error(
			    "Audio Sourceの切り替えには真偽値が必要です。");
	return {
	    PathUtils::FromUtf8(v.at("clip").get<std::string>()),
	    v.at("volume").get<float>(),
	    v.at("loop").get<bool>(),
	    v.at("playOnStart").get<bool>(),
	    v.at("spatial").get<bool>(),
	    v.at("minDistance").get<float>(),
	    v.at("maxDistance").get<float>()};
}

constexpr struct ColliderShapeName {
	Collider::Shape shape = Collider::Shape::BOX;
	std::string_view name;
} kColliderShapes[]{
    {Collider::Shape::BOX, "Box"},
    {Collider::Shape::SPHERE, "Sphere"},
    {Collider::Shape::CAPSULE, "Capsule"},
};

Json WriteCollider(const Collider &collider) {
	const auto shape = std::ranges::find(kColliderShapes, collider.shape, &ColliderShapeName::shape);
	if (shape == std::end(kColliderShapes))
		throw std::runtime_error("Unknown Collider shape.");
	return {
	    {"center", ToJson(collider.center)},
	    {"shape", shape->name},
	    {"radius", collider.radius},
	    {"halfHeight", collider.halfHeight},
	    {"halfExtents", ToJson(collider.halfExtents)},
	    {"isTrigger", collider.isTrigger},
	    {"filter",
	     {{"layer", collider.filter.layer},
	      {"mask", collider.filter.mask}}}};
}

/// <summary>
/// 衝突設定に使う32ビット符号なし整数を、切り捨てや桁あふれなしで読み込む
/// </summary>
/// <param name="value">0からUINT32_MAXまでのJSON整数</param>
/// <returns>読み込んだ整数。型や範囲が無効な場合は例外</returns>
std::uint32_t ReadCollisionValue(const Json &value) {
	if (!value.is_number_unsigned() ||
	    value.get<std::uint64_t>() >
	        (std::numeric_limits<std::uint32_t>::max)()) {
		throw std::runtime_error(
		    "衝突設定には32ビット符号なし整数が必要です。");
	}

	return value.get<std::uint32_t>();
}

Collider ReadCollider(const Json &collider) {
	Collider result{ReadFloat3(collider.at("center")),
	             ReadFloat3(collider.at("halfExtents"))};
	const auto name = collider.at("shape").get<std::string>();
	const auto shape = std::ranges::find(kColliderShapes, name, &ColliderShapeName::name);
	if (shape == std::end(kColliderShapes))
		throw std::runtime_error("Unknown Collider shape.");
	result.shape = shape->shape;
	if (!collider.at("radius").is_number() ||
	    !collider.at("halfHeight").is_number())
		throw std::runtime_error(
		    "Collider dimensions must be numbers.");
	result.radius =
	    collider.at("radius").get<float>();
	result.halfHeight =
	    collider.at("halfHeight").get<float>();

	result.isTrigger =
	    collider.at("isTrigger").get<bool>();

	const auto &filter = collider.at("filter");
	result.filter = {
	    ReadCollisionValue(filter.at("layer")),
	    ReadCollisionValue(filter.at("mask"))};
	return result;
}

void WriteDirectionalAndSpotLightsAndTint(Json &encoded, const SceneObject &object) {
	if (object.directionalLight) {
		const auto &light = *object.directionalLight;
		encoded["directionalLight"] = {
		    {"color", light.color},
		    {"intensity", light.intensity},
		    {"shadows", WriteShadows(light.shadows)}};
	}

	if (object.spotLight) {
		const auto &light = *object.spotLight;
		encoded["spotLight"] = {
		    {"color", light.color},
		    {"intensity", light.intensity},
		    {"range", light.range},
		    {"innerAngle", light.innerAngle},
		    {"outerAngle", light.outerAngle}};
	}

	if (object.colorTint) {
		encoded["colorTint"] = {
		    {"color", ToJson(object.colorTint->color)}};
	}
}

void WriteInteractiveComponents(Json &encoded, const SceneObject &object) {
	if (object.collider) {
		encoded["collider"] = WriteCollider(*object.collider);
	}

	if (object.camera) {
		encoded["camera"] = WriteCamera(*object.camera);
	}

	if (object.character) {
		encoded["character"] = WriteCharacter(*object.character);
	}

	if (object.followCamera) {
		encoded["followCamera"] = WriteFollowCamera(*object.followCamera);
	}

	if (object.triggerActions) {
		encoded["triggerActions"] = SceneTriggerActionsSerializer::Write(*object.triggerActions);
	}

	if (object.respawn) {
		encoded["respawn"] = WriteRespawn(*object.respawn);
	}
}

Json WriteSceneObject(SceneObjectId id, const SceneObject &object) {
	Json encoded{
	    {"id", id},
	    {"parent", object.GetParentId()},
	    {"active", object.active},
	    {"name", object.name},
	    {"tag", object.tag},
	    {"transform", WriteTransform(object.transform)},
	};

	if (object.mesh) {
		encoded["mesh"] = {
		    {"model", PathUtils::ToUtf8(object.mesh->modelPath)}};
		if (object.mesh->preload)
			encoded["mesh"]["preload"] = true;
	}

	if (object.meshRenderer) {
		encoded["meshRenderer"] = WriteMeshRenderer(*object.meshRenderer);
	}

	if (object.prefabLink) {
		encoded["prefabLink"] = WritePrefabLink(*object.prefabLink);
	}

	if (object.audioSource) {
		encoded["audioSource"] = WriteAudioSource(*object.audioSource);
	}

	if (object.audioListener) {
		encoded["audioListener"] = Json::object();
		if (object.audioListener->preferred)
			encoded["audioListener"]["preferred"] = true;
	}

	if (object.pointLight) {
		const auto &light = *object.pointLight;
		encoded["pointLight"] = {{"color", light.color},
		                                {"intensity", light.intensity},
		                                {"range", light.range}};
	}

	SceneAnimationClipSerializer::Write(encoded, object);
	SceneUISerializer::Write(encoded, object);
	SceneRigidBodySerializer::Write(encoded, object);

	if (object.script) {
		encoded["script"] = SceneScriptSerializer::Write(*object.script);
	}

	if (object.animator) {
		encoded["animator"] = WriteAnimator(*object.animator);
	}

	if (object.particleEmitter) {
		encoded["particleEmitter"] = WriteParticleEmitter(*object.particleEmitter);
	}

	if (object.transformAnimation) {
		encoded["transformAnimation"] = WriteTransformAnimation(*object.transformAnimation);
	}

	if (object.motionPath) {
		encoded["motionPath"] = WriteMotionPath(*object.motionPath);
	}

	WriteDirectionalAndSpotLightsAndTint(encoded, object);
	WriteInteractiveComponents(encoded, object);
	return encoded;
}

Json WriteLighting(const LightingSettings &lighting) {
	// バージョン89の読み込みに必要なキーを保持する。
	return {{"direction", {1.0f, -1.0f, 1.0f}},
	        {"color", {1.0f, 1.0f, 1.0f}},
	        {"intensity", 0.8f},
	        {"ambient", lighting.ambient},
	        {"shadows", WriteShadows(ShadowSettings{})}};
}

LightingSettings ReadLighting(const Json &value) {
	return LightingSettings{value.at("ambient").get<float>()};
}

void ApplySceneEnvironment(const Json &document, Scene &candidate) {
	if (const auto lighting = document.find("lighting");
	    lighting != document.end() && !candidate.SetLighting(ReadLighting(*lighting))) {
		throw std::runtime_error("シーンの照明設定が無効です。");
	}
}

// 親子合成後の形状とは別に、物体単体の設定を保存・読み込みで共通に検証する。
void ValidateObjectSettings(const SceneObject &object, SceneObjectId id) {
	if (!TransformUtils::IsValid(object.transform)) {
		throw std::runtime_error("Transformが無効です。");
	}
	if (!SceneObject::IsValidTag(object.tag)) {
		throw std::runtime_error("物体のタグが無効です。");
	}
	if ((object.mesh && !object.mesh->IsValid()) ||
	    (object.meshRenderer && !object.meshRenderer->IsValid())) {
		throw std::runtime_error(
		    std::format("MeshまたはMesh Rendererの設定が無効です。物体ID: {}", id));
	}
	if (object.colorTint && !object.colorTint->IsValid()) {
		throw std::runtime_error("色の設定が無効です。");
	}
	if (object.collider && !ColliderUtils::IsValid(*object.collider)) {
		throw std::runtime_error("衝突用ボックスが無効です。");
	}
	ValidateGameplayComponents(object, id);
	if (object.animationClip && !object.animationClip->IsValid()) {
		throw std::runtime_error(
		    std::format("Animation Clip settings are invalid. Object ID: {}.", id));
	}
	if (!SceneUISerializer::IsValid(object)) {
		throw std::runtime_error(
		    std::format("UI component settings are invalid. Object ID: {}.", id));
	}
}

// 比較元はJSON変換の省略にだけ使い、シーン構造と物体設定は毎回検証する。
Json BuildSceneObjects(const Scene &scene, auto shouldEncode) {
	ValidateWorldTransformsAndColliders(scene);

	ValidatePrefabLinks(scene);
	Json objects = Json::array();

	for (const auto &[id, object] : scene.GetObjects()) {
		ValidateObjectSettings(object, id);

		if (shouldEncode(id, object))
			objects.push_back(WriteSceneObject(id, object));
	}
	return objects;
}

Json BuildSceneDocument(const Scene &scene) {
	Json document{
	    {"format", kSceneFormat},
	    {"version", SceneSerializer::kCurrentVersion},
	    {"objects", BuildSceneObjects(scene, [](auto, const auto &) { return true; })},
	};

	if (const auto &lighting = scene.GetLighting()) {
		document["lighting"] = WriteLighting(*lighting);
	}

	return document;
}

bool SerializeScene(const Scene &scene, auto output) {
	return WithSceneDiagnostics("Serialize", nullptr, [&] {
		output(BuildSceneDocument(scene));
	});
}

std::string FormatSceneDocument(const Json &document) {
	auto text = document.dump(2);
	text += '\n';
	return text;
}

// プロジェクト内のシーンでは、同じプロジェクト内の素材を相対パスで記録する。
Json BuildSceneFileDocument(const Scene &scene, const std::filesystem::path &file,
                            const std::filesystem::path &projectRoot) {
	if (projectRoot.empty())
		return BuildSceneDocument(scene);

	const auto root = std::filesystem::weakly_canonical(projectRoot);
	const auto sceneDirectory = SceneFileDirectory(file);
	if (TryProjectRelativePath(root, sceneDirectory / file.filename()).empty())
		return BuildSceneDocument(scene);

	Scene snapshot;
	snapshot.CopyFrom(scene);
	RewriteProjectReferences(snapshot, [&](const auto &path) {
		return EncodeProjectReference(path, root);
	});

	auto document = BuildSceneDocument(snapshot);
	document[kProjectRootField] =
	    PathUtils::ToUtf8(root.lexically_relative(sceneDirectory));
	return document;
}

class DiscardedJsonOutput final : public std::streambuf {
  protected:
	std::streamsize xsputn(const char *, std::streamsize count) override {
		return count;
	}

	int_type overflow(int_type character) override {
		return traits_type::not_eof(character);
	}
};

// テキストを保存せず、UTF-8などのJSON出力時のエラーを検出する。
void ValidateJsonOutput(const Json &document) {
	DiscardedJsonOutput buffer;
	std::ostream output(&buffer);
	output << document;
}

} // namespace

bool SceneSerializer::Serialize(const Scene &scene, std::string &text) {
	return SerializeScene(scene, [&](const Json &document) {
		text = FormatSceneDocument(document);
	});
}

bool EmbeddedSceneDocument::Write(const Scene &scene, nlohmann::json &document) {
	return SerializeScene(scene, [&](Json value) {
		ValidateJsonOutput(value);
		document = std::move(value);
	});
}

bool SceneSerializer::Validate(const Scene &scene) {
	return SerializeScene(scene, ValidateJsonOutput);
}

bool SceneSerializer::ReplaceObjectsIfSerializable(
    Scene &scene, std::map<SceneObjectId, SceneObject> objects) {
	Scene candidate;
	candidate.ReplaceObjects(std::move(objects));
	if (!candidate.SetLighting(scene.GetLighting()) ||
	    !Validate(candidate))
		return false;
	scene.AdoptValidatedObjects(candidate);
	return true;
}

bool SceneSerializer::ValidateChanges(const Scene &scene, const Scene &validated) {
	return WithSceneDiagnostics("Serialize", nullptr, [&] {
		ValidateJsonOutput(BuildSceneObjects(scene, [&](SceneObjectId id, const SceneObject &object) {
			const auto *previous = validated.FindObject(id);
			return !previous || !(*previous == object);
		}));
	});
}

bool SceneSerializer::ValidateChangedObjects(
    const Scene &scene, std::span<const SceneObjectId> changed) {
	return WithSceneDiagnostics("Serialize", nullptr, [&] {
		auto next = changed.begin();
		ValidateJsonOutput(BuildSceneObjects(scene, [&](SceneObjectId id, const SceneObject &) {
			while (next != changed.end() && *next < id)
				++next;
			return next != changed.end() && *next == id;
		}));
	});
}

bool SceneSerializer::SerializeForFile(
    const Scene &scene, std::string &text, const std::filesystem::path &filePath,
    const std::filesystem::path &projectRoot) {
	return WithSceneDiagnostics("SerializeForFile", nullptr, [&] {
		const auto targetPath = PathUtils::ResolveFromExecutable(filePath);
		text = FormatSceneDocument(BuildSceneFileDocument(scene, targetPath, projectRoot));
	});
}

bool SceneSerializer::Save(const Scene &scene,
                           const std::filesystem::path &filePath,
                           const std::filesystem::path &projectRoot,
                           std::string *savedText, bool overwrite,
                           std::string *error) {
	const bool saved = WithSceneDiagnostics("Save", error, [&] {
		const auto targetPath = PathUtils::ResolveFromExecutable(filePath);
		auto text = FormatSceneDocument(BuildSceneFileDocument(scene, targetPath, projectRoot));
		std::filesystem::create_directories(targetPath.parent_path());

		std::string writeError;

		if (!FileUtils::WriteTextAtomically(targetPath, text, writeError, overwrite)) {
			throw std::runtime_error(writeError);
		}

		if (savedText) {
			savedText->swap(text);
		}
	});
	if (saved) {
		// 書き込み完了後の通知に失敗しても、保存結果は成功のまま返す。
		try {
			Logger::Info("シーンを保存しました。");
		} catch (const std::exception &) {
		}
	}
	return saved;
}

namespace {
SceneObjectId ReadObjectId(const Json &object, std::string_view key,
                           std::string_view field) {
	const auto value = object.find(key);
	if (value == object.end() || !value->is_number_unsigned())
		throw std::runtime_error(
		    std::format("{} には符号なし整数が必要です。", field));
	return value->get<SceneObjectId>();
}

void ReadDirectionalAndSpotLightsAndTint(const Json &item, SceneObject &object) {
	if (item.contains("directionalLight")) {
		const auto &light = item.at("directionalLight");
		const auto color = ReadFloat3(light.at("color"));
		object.directionalLight = DirectionalLightComponent{
		    {color.x, color.y, color.z},
		    light.at("intensity").get<float>(),
		    ReadShadows(light.at("shadows"))};
	}

	if (item.contains("spotLight")) {
		const auto &light = item.at("spotLight");

		for (const auto *field :
		     {"intensity", "range", "innerAngle", "outerAngle"}) {
			if (!light.at(field).is_number()) {
				throw std::runtime_error(
				    "Spot Lightの強さ・範囲・角度には数値が必要です。");
			}
		}

		const auto color = ReadFloat3(light.at("color"));
		object.spotLight =
		    SpotLightComponent{{color.x, color.y, color.z},
		                       light.at("intensity").get<float>(),
		                       light.at("range").get<float>(),
		                       light.at("innerAngle").get<float>(),
		                       light.at("outerAngle").get<float>()};
	}

	if (item.contains("colorTint")) {
		object.colorTint =
		    ColorTint{ReadFloat3(item.at("colorTint").at("color"))};
	}
}

void ReadInteractiveComponents(const Json &item, SceneObject &object) {
	if (item.contains("collider")) {
		object.collider = ReadCollider(item.at("collider"));
	}

	if (item.contains("camera")) {
		object.camera = ReadCamera(item.at("camera"));
	}

	if (item.contains("character")) {
		object.character = ReadCharacter(item.at("character"));
	}

	if (item.contains("followCamera")) {
		object.followCamera = ReadFollowCamera(item.at("followCamera"));
	}

	if (item.contains("prefabLink")) {
		object.prefabLink = ReadPrefabLink(item.at("prefabLink"));
	}

	if (item.contains("triggerActions")) {
		object.triggerActions = SceneTriggerActionsSerializer::Read(item.at("triggerActions"));
	}

	if (item.contains("respawn")) {
		object.respawn = ReadRespawn(item.at("respawn"));
	}
}

SceneObject ReadSceneObject(const Json &item, SceneObjectId id) {
	SceneObject object;
	object.active = item.at("active").get<bool>();
	object.name = item.at("name").get<std::string>();
	object.tag = item.at("tag").get<std::string>();

	if (object.name.empty()) {
		object.name = "Object";
	}

	if (item.contains("mesh")) {
		const auto &mesh = item.at("mesh");
		object.mesh = MeshComponent{PathUtils::FromUtf8(
		    mesh.at("model").get<std::string>()),
		                            mesh.value("preload", false)};
	}

	if (item.contains("meshRenderer")) {
		object.meshRenderer = ReadMeshRenderer(item.at("meshRenderer"));
	}

	if (item.contains("audioSource")) {
		object.audioSource = ReadAudioSource(item.at("audioSource"));
	}

	if (item.contains("audioListener")) {
		if (!item.at("audioListener").is_object())
			throw std::runtime_error(
			    "Audio Listenerの設定にはオブジェクトが必要です。");
		object.audioListener.emplace().preferred =
		    item.at("audioListener").value("preferred", false);
	}

	if (item.contains("pointLight")) {
		const auto &light = item.at("pointLight");

		if (!light.at("intensity").is_number() ||
		    !light.at("range").is_number()) {
			throw std::runtime_error(
			    "Point Lightの強さと範囲には数値が必要です。");
		}

		const auto color = ReadFloat3(light.at("color"));
		object.pointLight =
		    PointLightComponent{{color.x, color.y, color.z},
		                        light.at("intensity").get<float>(),
		                        light.at("range").get<float>()};
	}

	SceneAnimationClipSerializer::Read(item, object);
	SceneUISerializer::Read(item, object);
	SceneRigidBodySerializer::Read(item, object);

	if (item.contains("script")) {
		object.script = SceneScriptSerializer::Read(item.at("script"));
	}

	if (item.contains("animator")) {
		object.animator = ReadAnimator(item.at("animator"));
	}

	if (item.contains("particleEmitter")) {
		object.particleEmitter = ReadParticleEmitter(item.at("particleEmitter"));
	}

	if (item.contains("transformAnimation")) {
		object.transformAnimation = ReadTransformAnimation(item.at("transformAnimation"));
	}

	if (item.contains("motionPath")) {
		object.motionPath = ReadMotionPath(item.at("motionPath"));
	}

	ReadDirectionalAndSpotLightsAndTint(item, object);
	ReadInteractiveComponents(item, object);

	object.transform = ReadTransform(item.at("transform"));
	ValidateObjectSettings(object, id);

	return object;
}

// 物体をIDで索引化し、重複を検出する。親子関係は全件取得後に検証する。
std::map<SceneObjectId, SceneObject> ReadSceneObjects(const Json &items) {
	std::map<SceneObjectId, SceneObject> objects;

	for (const auto &item : items) {
		const auto id = ReadObjectId(item, "id", "物体ID");
		const auto parentId = ReadObjectId(item, "parent", "親ID");
		auto object = ReadSceneObject(item, id);
		const bool inserted =
		    objects.try_emplace(id, std::move(object), parentId).second;

		if (!inserted) {
			throw std::runtime_error(std::format("物体IDが重複しています: {}", id));
		}
	}
	return objects;
}

void ValidateSceneDocumentHeader(const Json &document,
                                 const std::filesystem::path &projectRoot) {
	const auto format = document.find("format");
	const auto version = document.find("version");
	if (format == document.end() || *format != kSceneFormat ||
	    version == document.end() || !version->is_number_integer() ||
	    *version != SceneSerializer::kCurrentVersion) {
		throw std::runtime_error("未対応のシーンファイル形式です。");
	}

	if (document.contains(kProjectRootField) && projectRoot.empty()) {
		throw std::runtime_error("The scene requires a valid project root.");
	}

	if (document.value("legacyDirectionalLight", false))
		throw std::runtime_error("The scene requires legacy lighting migration.");
}

void ApplySceneDocument(Scene &scene, const Json &document,
                        const std::filesystem::path &projectRoot, SceneDocumentKind kind) {
	ValidateSceneDocumentHeader(document, projectRoot);

	const auto &items = RequireSceneObjects(document);
	if (kind == SceneDocumentKind::PREFAB_BASELINE &&
	    std::ranges::any_of(items, [](const auto &item) { return item.contains("prefabLink"); }))
		throw std::runtime_error("Prefab baselines cannot contain nested links.");

	// 親が後から現れる場合もあるので、全件をIDで索引化してから階層を検証する。
	auto objects = ReadSceneObjects(items);
	Scene candidate;
	candidate.ReplaceObjects(std::move(objects));
	ApplySceneEnvironment(document, candidate);
	ValidateWorldTransformsAndColliders(candidate);

	if (!projectRoot.empty()) {
		RewriteProjectReferences(candidate, [&](const auto &path) {
			return DecodeProjectReference(path, projectRoot);
		});
	}

	// プレハブの検証には復元済みの素材参照を使う。
	ValidatePrefabLinks(candidate);

	// 全データの読み込みに成功してから、現在のシーンへ反映する。
	scene.AdoptValidated(candidate);
}

std::filesystem::path ParseAndApplySceneFile(
    Scene &scene, auto &input, const std::filesystem::path &filePath) {
	const auto document = Json::parse(input);
	auto root = ResolveSceneProjectRoot(document, filePath);
	ApplySceneDocument(scene, document, root);
	return root;
}

} // namespace

bool EmbeddedSceneDocument::Read(Scene &scene, const nlohmann::json &document) {
	return WithSceneDiagnostics("ReadEmbedded", nullptr, [&] {
		ApplySceneDocument(scene, document);
	});
}

bool SceneSerializer::Deserialize(Scene &scene, std::string_view text,
                                  const std::filesystem::path &filePath,
                                  std::filesystem::path *projectRoot,
                                  std::string *error) {
	return WithSceneDiagnostics("Deserialize", error, [&] {
		auto root = ParseAndApplySceneFile(scene, text, filePath);
		if (projectRoot) {
			projectRoot->swap(root);
		}
	});
}

bool SceneSerializer::Load(Scene &scene,
                           const std::filesystem::path &filePath,
                           std::string *error) {
	return WithSceneDiagnostics("Load", error, [&] {
		const auto source = PathUtils::ResolveFromExecutable(filePath);
		auto input = FileUtils::OpenBinaryInput(source,
		                                        "シーンファイルを開けませんでした。");
		ParseAndApplySceneFile(scene, input, source);
	});
}
