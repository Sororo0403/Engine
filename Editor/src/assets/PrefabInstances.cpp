#include "assets/PrefabInstances.h"

#include "scene/PrefabSerializer.h"
#include "assets/SceneAssetValidation.h"
#include "history/EditorHistory.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/EmbeddedSceneDocument.h"
#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneObjectReferences.h"
#include "scene/SceneSerializer.h"
#include <algorithm>
#include <format>
#include <iterator>
#include <json.hpp>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>

namespace {
using Json = nlohmann::json;
using IdMap = std::map<SceneObjectId, SceneObjectId>;

// 配置のルートだけが、素材・基準シーン・全元IDの対応表を保持する。
void SetPrefabRootData(PrefabLinkComponent &link, const std::filesystem::path &asset,
                       std::string baseline, const IdMap &mappings) {
	link.asset = asset;
	link.baseline = std::move(baseline);
	link.objects.assign(mappings.begin(), mappings.end());
}

/// <summary>
/// 基準値用に、Prefabリンクを含まないシーンをJSONへ変換する
/// </summary>
/// <param name="scene">変換するシーン</param>
/// <returns>検証済みJSON。無効なデータは例外</returns>
Json Document(const Scene &scene) {
	Json document;

	if (!EmbeddedSceneDocument::Write(scene, document)) {
		throw std::runtime_error("Could not encode the Prefab scene.");
	}

	return document;
}

/// <summary>
/// アセットの単独の根を取得し、外部物体への参照を拒否する
/// </summary>
/// <param name="source">リンクを含まないアセット階層</param>
/// <returns>根のID。設定や階層が無効な場合は例外</returns>
SceneObjectId RequirePrefabAssetRoot(const Scene &source) {
	SceneObjectId root = 0;
	std::string error;
	if (!PrefabSerializer::Validate(source, root, error))
		throw std::runtime_error(error);
	return root;
}

/// <summary>
/// 素材の存在・内容を確認する。編集中のシーンへはまだ追加しない
/// </summary>
/// <param name="source">読み込んだ最新アセット</param>
void ValidateResources(const Scene &source) {
	const auto issues = SceneAssetValidation::Inspect(source);

	if (!issues.empty()) {
		throw std::runtime_error(issues.front().message);
	}
}

/// <summary>
/// 所属する根の基準値を読み込み、保存した対応表と元の根を確認する
/// </summary>
/// <param name="link">根が保持するリンク</param>
/// <param name="result">読み込む基準シーン</param>
// 前回取り込んだ素材の状態を復元し、リンクが記録したルートと照合する。
void ReadInstanceBaseline(const PrefabLinkComponent &link, Scene &result) {
	if (!link.IsValid() || link.asset.empty() ||
	    !SceneSerializer::Deserialize(result, link.baseline) ||
	    RequirePrefabAssetRoot(result) != link.source) {
		throw std::runtime_error("The Prefab baseline is invalid. Unpack the "
		                         "instance to keep its objects.");
	}
}

/// <summary>
/// アセットを基準の配置へ平行移動し、世界座標の復帰設定も合わせる
/// </summary>
/// <param name="scene">変更するアセット用コピー</param>
/// <param name="root">根の元ID</param>
/// <param name="position">基準にするワールド位置</param>
void AlignPrefabToPosition(Scene &scene, SceneObjectId root,
           const DirectX::XMFLOAT3 &position) {
	auto &rootPosition = scene.FindObject(root)->transform.translation;
	const DirectX::XMFLOAT3 delta{position.x - rootPosition.x,
	                              position.y - rootPosition.y,
	                              position.z - rootPosition.z};
	rootPosition = position;

	for (const auto &[id, value] : scene.GetObjects()) {
		if (value.respawn)
			scene.FindObject(id)->respawn->Translate(delta);
	}
}

/// <summary>
/// 元IDの物体を、配置先IDへ付け替えた比較用データにする
/// </summary>
/// <param name="source">基準または最新アセットの物体</param>
/// <param name="id">元ID</param>
/// <param name="map">元IDから配置先IDへの対応。0は配置から削除済み</param>
/// <returns>配置先のIDを使う物体データ</returns>
Json Mapped(SceneObject source, SceneObjectId id, const IdMap &map) {
	const auto parent = source.GetParentId();
	SceneObjectReferences::Remap(source, map);
	const auto instance = map.at(id);
	source.prefabLink.reset();
	// 単体でシーン形式に変換してから、配置先のIDと親IDを設定する。
	Scene single;
	single.ReplaceObjects({{1, SceneObject{std::move(source), 0}}});
	auto document = Document(single);
	auto object = std::move(document.at("objects").at(0));
	object["id"] = instance;
	object["parent"] = parent ? map.at(parent) : 0;
	return object;
}

std::set<std::string> CollectOverrideKeys(const Json &base, const Json &current,
                                          const Json &latest) {
	std::set<std::string> keys;

	for (const auto *value : {&base, &current, &latest}) {
		for (auto it = value->begin(); it != value->end(); ++it) {
			keys.insert(it.key());
		}
	}
	return keys;
}

const Json *FindOverrideField(const Json &value, const std::string &key) {
	const auto found = value.find(key);
	return found == value.end() ? nullptr : &*found;
}

/// <summary>
/// 個別に変えた値を残し、基準から変えていない項目だけを最新値へ更新する
/// </summary>
/// <param name="base">更新前の値。未設定は項目なし</param>
/// <param name="current">配置後に編集した値</param>
/// <param name="latest">アセットの新しい値</param>
/// <returns>合成した値。配列と任意コンポーネントの追加・削除は一単位として扱う</returns>
std::optional<Json> MergePrefabOverrides(const Json *base, const Json *current,
                                        const Json *latest) {
	if (current == base || (current && base && *current == *base)) {
		return latest ? std::optional{*latest} : std::nullopt;
	}

	if (!base || !current || !latest || !base->is_object() ||
	    !current->is_object() || !latest->is_object()) {
		return current ? std::optional{*current} : std::nullopt;
	}

	Json result = Json::object();

	for (const auto &key : CollectOverrideKeys(*base, *current, *latest)) {
		if (auto value = MergePrefabOverrides(
		        FindOverrideField(*base, key), FindOverrideField(*current, key),
		        FindOverrideField(*latest, key))) {
			result[key] = std::move(*value);
		}
	}

	return result;
}

/// <summary>
/// 変更対象外のPrimary Cameraを保ち、新しい配置でPrimaryを重複させない
/// </summary>
/// <param name="scene">更新する候補</param>
/// <param name="affected">今回の配置または更新対象</param>
void PreservePrimaryCamera(Scene &scene, const std::set<SceneObjectId> &affected) {
	bool hasPrimaryCamera =
	    std::ranges::any_of(scene.GetObjects(), [&](const auto &entry) {
		    return !affected.contains(entry.first) && entry.second.camera &&
		           entry.second.camera->primary;
	    });
	for (const auto id : affected) {
		auto *object = scene.FindObject(id);

		if (object && object->camera && object->camera->primary) {
			object->camera->primary = !hasPrimaryCamera;
			hasPrimaryCamera = true;
		}
	}
}

struct RefreshMappings {
	IdMap current;
	std::set<SceneObjectId> originalMembers;
	IdMap mappings;
};

RefreshMappings PrepareRefreshMappings(const Scene &scene, SceneObjectId root,
                                       const Scene &next, const Scene &base,
                                       const IdMap &baselineMap, bool revert,
                                       const IdMap &adopt) {
	IdMap current;
	std::set<SceneObjectId> originalMembers;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (object.prefabLink && object.prefabLink->root == root) {
			if (current.try_emplace(object.prefabLink->source, id).second)
				originalMembers.insert(id);
		}
	}

	IdMap mappings;

	for (const auto &[source, value] : next.GetObjects()) {
		(void)value;

		if (const auto found = current.find(source); found != current.end()) {
			mappings[source] = found->second;
		} else if (const auto adopted = adopt.find(source);
		           adopted != adopt.end() && scene.Contains(adopted->second)) {
			mappings[source] = adopted->second;
			current[source] = adopted->second;
		} else {
			// 元の対応は、更新で保持する個別削除の記録にも使う。
			const auto original = baselineMap.find(source);
			mappings[source] = !revert && base.Contains(source) && original != baselineMap.end()
			                       ? original->second : 0;
		}
	}
	return {std::move(current), std::move(originalMembers), std::move(mappings)};
}

std::set<SceneObjectId> PlaceRefreshMembers(Scene &scene, const Scene &next, const Scene &base,
                                            const IdMap &current, bool revert, IdMap &mappings) {
	std::vector<SceneObjectId> order;

	if (!SceneHierarchy::GetEvaluationOrder(next, order)) {
		throw std::runtime_error("The asset hierarchy is invalid.");
	}

	std::set<SceneObjectId> placedSources;

	for (const auto source : order) {
		if (current.contains(source)) {
			placedSources.insert(source);
			continue;
		}

		if (!revert && base.Contains(source)) {
			continue;
		}

		const auto parent = next.FindObject(source)->GetParentId();

		if (parent && !placedSources.contains(parent)) {
			continue;
		}

		mappings[source] = scene.CreateObject("Prefab Object");
		placedSources.insert(source);
	}
	return placedSources;
}

std::set<SceneObjectId> FindRemovedMembers(
    const Scene &scene, const Scene &next, const Scene &base, const IdMap &current,
    const IdMap &baselineMap, const std::set<SceneObjectId> &originalMembers,
    const std::map<SceneObjectId, Json> &objects, bool revert) {
	std::set<SceneObjectId> remove;

	for (const auto &[source, id] : current) {
		if (next.Contains(source)) {
			continue;
		}

		if (revert || (base.Contains(source) &&
		               objects.at(id) == Mapped(*base.FindObject(source),
		                                        source, baselineMap))) {
			remove.insert(id);
		}
	}

	if (revert) {
		for (const auto id : originalMembers) {
			std::vector<SceneObjectId> subtree;

			if (!SceneHierarchy::GetSubtree(scene, id, subtree)) {
				throw std::runtime_error(
				    "The current instance hierarchy is invalid.");
			}

			for (const auto child : subtree) {
				if (!originalMembers.contains(child)) {
					remove.insert(child);
				}
			}
		}
	}
	return remove;
}

std::set<SceneObjectId> MergeRefreshMembers(
    const Scene &next, const Scene &base, const IdMap &current, const IdMap &baselineMap,
    const IdMap &mappings, const IdMap &references, const std::set<SceneObjectId> &placedSources,
    SceneObjectId rootSource, SceneObjectId root, SceneObjectId parent, bool revert,
    std::map<SceneObjectId, Json> &objects, std::set<SceneObjectId> &remove) {
	std::set<SceneObjectId> affected;

	for (const auto source : placedSources) {
		const auto id = mappings.at(source);
		auto latestObject = Mapped(*next.FindObject(source), source, references);
		Json merged;

		if (!revert && current.contains(source) && base.Contains(source)) {
			const auto previous = Mapped(*base.FindObject(source), source, baselineMap);
			merged = *MergePrefabOverrides(&previous, &objects.at(id), &latestObject);
		} else {
			merged = std::move(latestObject);
		}

		if (source == rootSource) {
			merged["parent"] = parent;
			merged["transform"] = objects.at(root).at("transform");
		}

		objects[id] = std::move(merged);
		remove.erase(id);
		affected.insert(id);
	}
	return affected;
}

void PreserveLocalAncestors(const std::map<SceneObjectId, Json> &objects,
                            std::set<SceneObjectId> &remove) {
	// 残すローカル子を持つ古い親は、通常物体として残して階層を壊さない。
	for (const auto &[id, object] : objects) {
		if (remove.contains(id))
			continue;

		auto parent = object.at("parent").get<SceneObjectId>();
		while (remove.erase(parent) != 0) {
			const auto ancestor = objects.find(parent);
			if (ancestor == objects.end())
				break;
			parent = ancestor->second.at("parent").get<SceneObjectId>();
		}
	}
}

void RestoreRefreshLinks(
    const Scene &scene, const Scene &next, Scene &result, SceneObjectId root,
    const PrefabLinkComponent &link, const IdMap &mappings,
    const std::set<SceneObjectId> &placedSources, const std::set<SceneObjectId> &remove) {
	// 別の配置のリンクは、物体とそのルートが更新後も残る場合に引き継ぐ。
	for (const auto &[id, original] : scene.GetObjects()) {
		const auto &previous = original.prefabLink;
		if (!previous || previous->root == root || !result.Contains(previous->root))
			continue;
		if (auto *object = result.FindObject(id))
			object->prefabLink = previous;
	}

	for (const auto source : placedSources) {
		const auto id = mappings.at(source);
		result.FindObject(id)->prefabLink =
		    PrefabLinkComponent{root, source, {}, {}, {}};
	}

	SetPrefabRootData(*result.FindObject(root)->prefabLink,
	                  link.asset, Document(next).dump(2), mappings);
	if (!remove.empty()) {
		const std::vector<SceneObjectId> removed(remove.begin(), remove.end());
		for (const auto id : result.GetObjects() | std::views::keys) {
			SceneObjectReferences::ClearTargets(*result.FindObject(id), removed);
		}
	}
}

/// <summary>
/// 1配置を更新し、個別削除・追加とアセット側の構造変更をまとめて扱う
/// </summary>
/// <param name="scene">作業中のシーン</param>
/// <param name="root">配置の根</param>
/// <param name="latest">素材を検証済みの最新アセット</param>
/// <param name="revert">個別編集を取り消すか</param>
/// <param name="adopt">アセットへ保存したローカル追加物体の対応。通常更新は空</param>
void RefreshOne(Scene &scene, SceneObjectId root, const Scene &latest,
                bool revert, const IdMap &adopt) {
	const auto &originalRoot = *scene.FindObject(root);
	const auto &link = *originalRoot.prefabLink;
	const IdMap baselineMap(link.objects.begin(), link.objects.end());
	Scene base, next;
	ReadInstanceBaseline(link, base);

	if (RequirePrefabAssetRoot(latest) != link.source) {
		throw std::runtime_error("The Prefab root identity changed. Unpack and "
		                         "recreate this instance.");
	}

	next.ReplaceObjects(latest.GetObjects());
	auto anchor = base.FindObject(link.source)->transform.translation;

	if (revert) {
		SceneWorldTransform world;

		if (!SceneHierarchy::GetWorldTransform(scene, root, world)) {
			throw std::runtime_error("The Prefab root transform is invalid.");
		}

		anchor = world.GetPosition();
	}

	AlignPrefabToPosition(next, link.source, anchor);

	auto [current, originalMembers, mappings] =
	    PrepareRefreshMappings(scene, root, next, base, baselineMap, revert, adopt);

	const auto placedSources = PlaceRefreshMembers(scene, next, base, current, revert, mappings);

	// 対応表には個別に削除した物体のIDも残す。参照の付け替えではそのIDを使わない。
	IdMap references = mappings;

	for (auto &[source, id] : references) {
		if (!placedSources.contains(source)) {
			id = 0;
		}
	}

	auto document = Document(scene);
	auto &documentObjects = document.at("objects");
	std::map<SceneObjectId, Json> objects;
	for (auto &object : documentObjects) {
		const auto id = object.at("id").get<SceneObjectId>();
		// リンクは差分合成の対象外。物体の更新後に所属を設定する。
		object.erase("prefabLink");
		objects.emplace(id, std::move(object));
	}

	auto remove = FindRemovedMembers(scene, next, base, current, baselineMap,
	                                 originalMembers, objects, revert);

	const auto affected = MergeRefreshMembers(next, base, current, baselineMap, mappings,
	                                         references, placedSources, link.source, root,
	                                         originalRoot.GetParentId(), revert, objects, remove);

	if (!revert)
		PreserveLocalAncestors(objects, remove);

	for (const auto id : remove) {
		objects.erase(id);
	}

	documentObjects = Json::array();

	std::ranges::transform(objects | std::views::values,
	                       std::back_inserter(documentObjects),
	                       [](Json &object) { return std::move(object); });

	Scene result;

	if (!EmbeddedSceneDocument::Read(result, document)) {
		throw std::runtime_error(
		    "Prefab update conflicts with the current hierarchy or transforms. "
		    "The scene was kept.");
	}

	RestoreRefreshLinks(scene, next, result, root, link, mappings, placedSources, remove);

	PreservePrimaryCamera(result, affected);
	if (!SceneSerializer::Validate(result))
		throw std::runtime_error("Could not encode the Prefab scene.");
	scene.AdoptValidatedObjects(result);
}

/// <summary>
/// 同じアセットの配置を、1つの検証済み履歴操作で更新する
/// </summary>
/// <param name="history">編集対象</param>
/// <param name="root">指定した根</param>
/// <param name="revert">個別編集を取り消すか</param>
/// <param name="all">同じアセットの全配置を含めるか</param>
/// <param name="adopt">指定した根で追加済みの元ID対応</param>
/// <returns>true:成功 false:処理失敗。例外は呼び出し側で扱う</returns>
bool RefreshGroup(EditorHistory &history, SceneObjectId root, bool revert,
                  bool all, const IdMap &adopt = {}) {
	const auto &scene = history.GetScene();
	const auto &path = scene.FindObject(root)->prefabLink->asset;
	std::map<SceneObjectId, const Scene *> sourcesByRoot{{root, nullptr}};

	if (all) {
		for (const auto &[id, object] : scene.GetObjects()) {
			if (id != root && object.prefabLink && object.prefabLink->root == id &&
			    PathUtils::IsSameFile(object.prefabLink->asset, path)) {
				sourcesByRoot.try_emplace(id);
			}
		}
	}

	// 同じ実ファイルでも、素材の相対パスは各リンクが持つパスを基準に解決する。
	std::map<std::filesystem::path::string_type, Scene> loadedAssetsByPath;
	for (auto &[id, source] : sourcesByRoot) {
		const auto &asset = scene.FindObject(id)->prefabLink->asset;
		const auto [entry, inserted] = loadedAssetsByPath.try_emplace(asset.native());
		if (inserted) {
			std::string error;
			if (!PrefabSerializer::Load(asset, entry->second, error))
				throw std::runtime_error(error);
			ValidateResources(entry->second);
		}
		source = &entry->second;
	}

	const IdMap noAdoptedObjects;
	return history.ApplySceneChanges(
	    [&](Scene &candidate) {
		    for (const auto &[id, source] : sourcesByRoot) {
			    RefreshOne(candidate, id, *source, revert,
			               id == root ? adopt : noAdoptedObjects);
		    }

		    return true;
	    },
	    revert ? "Revert Prefab Overrides"
	    : all  ? "Refresh Prefab Instances"
	           : "Refresh Prefab");
}
} // namespace

SceneObjectId PrefabInstances::GetRoot(const Scene &scene,
                                       SceneObjectId member) {
	const auto *object = scene.FindObject(member);

	if (!object || !object->prefabLink) {
		return 0;
	}

	const auto root = object->prefabLink->root;
	const auto *owner = scene.FindObject(root);
	return owner && owner->prefabLink && owner->prefabLink->root == root &&
	               !owner->prefabLink->asset.empty()
	           ? root
	           : 0;
}

std::vector<SceneObjectId>
PrefabInstances::Instantiate(const std::filesystem::path &asset,
                             const Scene &placed, EditorHistory &history,
                             std::string &error) {
	try {
		error.clear();

		if (history.IsEditing()) {
			throw std::runtime_error(
			    "Finish the current edit before placing a Prefab.");
		}

		const auto sourceRoot = RequirePrefabAssetRoot(placed);
		ValidateResources(placed);
		const auto path = PathUtils::ResolveFromExecutable(asset);

		if (!PrefabSerializer::IsPrefabPath(path)) {
			throw std::runtime_error("Choose a Prefab asset.");
		}

		const auto baseline = Document(placed).dump(2);
		std::vector<SceneObjectId> ids;
		ids.reserve(placed.GetObjects().size());
		const bool applied = history.ApplySceneChanges(
		    [&](Scene &candidate) {
			    IdMap map;

			    for (const auto &[source, object] : placed.GetObjects()) {
				    const auto id =
				        candidate.CreateObject(SceneObject{object, 0});
				    map.emplace(source, id);
				    ids.push_back(id);
			    }

			    const auto root = map.at(sourceRoot);

			    // IDの対応がすべて揃ってから、親子関係と物体参照を設定する。
			    for (const auto &[source, id] : map) {
				    auto &object = *candidate.FindObject(id);
				    const auto parent = placed.FindObject(source)->GetParentId();

				    SceneObjectReferences::Remap(object, map);
				    object.prefabLink =
				        PrefabLinkComponent{root, source, {}, {}, {}};
				    if (parent && !SceneHierarchy::SetParent(candidate, id,
				                                             map.at(parent), false))
					    return false;
			    }

			    SetPrefabRootData(*candidate.FindObject(root)->prefabLink, path, baseline, map);
			    PreservePrimaryCamera(
			        candidate, std::set<SceneObjectId>{ids.begin(), ids.end()});
			    return true;
		    },
		    "Create Prefab Instance");
		if (!applied) {
			throw std::runtime_error("Could not create the linked Prefab "
			                         "instance. The scene was kept.");
		}

		return ids;
	} catch (const std::exception &exception) {
		error = exception.what();
		return {};
	}
}

bool PrefabInstances::Refresh(EditorHistory &history, SceneObjectId member,
                              std::string &error, bool revert) {
	try {
		error.clear();
		const auto root = GetRoot(history.GetScene(), member);

		if (!root || history.IsEditing()) {
			throw std::runtime_error(
			    "Select a linked Prefab and finish the current edit first.");
		}

		if (!RefreshGroup(history, root, revert, false)) {
			throw std::runtime_error(
			    "Could not record the Prefab update. The scene was kept.");
		}

		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool PrefabInstances::Unpack(EditorHistory &history, SceneObjectId member,
                             std::string &error) {
	try {
		error.clear();
		const auto root = GetRoot(history.GetScene(), member);

		if (!root || history.IsEditing()) {
			throw std::runtime_error(
			    "Select a linked Prefab and finish the current edit first.");
		}

		if (!history.ApplySceneChanges(
		        [&](Scene &candidate) {
			        for (const auto &[id, value] : candidate.GetObjects()) {
				        if (value.prefabLink &&
				            value.prefabLink->root == root) {
					        candidate.FindObject(id)->prefabLink.reset();
				        }
			        }

			        return true;
		        },
		        "Unpack Prefab")) {
			throw std::runtime_error(
			    "Could not unpack the Prefab. The scene was kept.");
		}
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

namespace {

std::pair<IdMap, IdMap> MapPrefabSources(const Scene &scene, SceneObjectId root,
                                        std::span<const SceneObjectId> subtree,
                                        SceneObjectId &counter) {
	IdMap inverse, adopt;

	for (const auto id : subtree) {
		const auto &object = *scene.FindObject(id);

		if (object.prefabLink && object.prefabLink->root != root) {
			throw std::runtime_error(
			    "Unpack nested Prefabs before saving this asset.");
		}

		SceneObjectId source = 0;

		if (object.prefabLink) {
			source = object.prefabLink->source;
		} else {
			if (counter == (std::numeric_limits<SceneObjectId>::max)()) {
				throw std::runtime_error(
				    "The Prefab source ID space is exhausted.");
			}

			source = counter++;
		}

		inverse.emplace(id, source);
		adopt.emplace(source, id);
	}
	return {std::move(inverse), std::move(adopt)};
}

std::map<SceneObjectId, SceneObject> MakePrefabAssetObjects(
    const Scene &scene, const Scene &base, SceneObjectId root,
    std::span<const SceneObjectId> subtree, const IdMap &inverse,
    const Transform &diskRootTransform, const DirectX::XMFLOAT3 &anchor,
    const SceneWorldTransform &world) {
	std::map<SceneObjectId, SceneObject> objects;

	for (const auto id : subtree) {
		auto object = *scene.FindObject(id);
		object.prefabLink.reset();

		if (SceneObjectReferences::HasExternal(object, subtree)) {
			throw std::runtime_error(
			    "Include external object references under the Prefab root "
			    "before saving.");
		}

		const auto source = inverse.at(id);
		const auto parent = id == root ? 0 : inverse.at(object.GetParentId());
		SceneObjectReferences::Remap(object, inverse);

		if (id == root) {
			object.transform = diskRootTransform;
		}

		if (object.respawn) {
			const auto *old = base.FindObject(source);
			const auto prior = old ? old->respawn : std::nullopt;
			const auto samePosition = [](const auto &a, const auto &b) {
				return a.x == b.x && a.y == b.y && a.z == b.z;
			};
			const auto at = prior && samePosition(prior->position,
			                                      object.respawn->position)
			                    ? anchor
			                    : world.GetPosition();
			object.respawn->position = {object.respawn->position.x - at.x,
			                            object.respawn->position.y - at.y,
			                            object.respawn->position.z - at.z};
			auto &respawn = *object.respawn;
			const bool retained = prior && prior->axis == respawn.axis &&
			                      prior->threshold == respawn.threshold;
			respawn.threshold -= respawn.Coordinate(retained ? anchor : world.GetPosition());
		}

		objects.try_emplace(source, std::move(object), parent);
	}
	return objects;
}

} // namespace

bool PrefabInstances::SaveToAsset(EditorHistory &history, SceneObjectId member,
                                  std::string &error) {
	try {
		error.clear();
		const auto root = GetRoot(history.GetScene(), member);

		if (!root || history.IsEditing()) {
			throw std::runtime_error(
			    "Select a linked Prefab and finish the current edit first.");
		}

		const auto &scene = history.GetScene();
		const auto link = *scene.FindObject(root)->prefabLink;
		Scene base, disk;
		ReadInstanceBaseline(link, base);
		SceneObjectId counter = 0;

		if (!PrefabSerializer::Load(link.asset, disk, error, &counter)) {
			return false;
		}

		if (RequirePrefabAssetRoot(disk) != link.source) {
			throw std::runtime_error("The Prefab root identity changed. "
			                         "Refresh or unpack the instance first.");
		}

		const auto diskRootTransform = disk.FindObject(link.source)->transform;
		AlignPrefabToPosition(disk, link.source,
		                      base.FindObject(link.source)->transform.translation);
		if (disk.GetObjects() != base.GetObjects()) {
			throw std::runtime_error(
			    "The Prefab asset changed outside this instance. Refresh "
			    "before saving to the asset.");
		}

		std::vector<SceneObjectId> subtree;
		SceneWorldTransform world;

		if (!SceneHierarchy::GetSubtree(scene, root, subtree) ||
		    !SceneHierarchy::GetWorldTransform(scene, root, world)) {
			throw std::runtime_error(
			    "The current Prefab hierarchy is invalid.");
		}

		const auto [inverse, adopt] = MapPrefabSources(scene, root, subtree, counter);
		const auto anchor = base.FindObject(link.source)->transform.translation;
		auto objects = MakePrefabAssetObjects(scene, base, root, subtree, inverse,
		                                      diskRootTransform, anchor, world);

		Scene source;
		source.ReplaceObjects(std::move(objects));
		RequirePrefabAssetRoot(source);
		ValidateResources(source);
		std::string text;
		if (!PrefabSerializer::Serialize(source, link.source, link.asset, text,
		                            error, counter) ||
		    !FileUtils::WriteTextAtomically(link.asset, text, error)) {
			return false;
		}
		try {
			if (!RefreshGroup(history, root, false, true, adopt)) {
				throw std::runtime_error(
				    "Could not record the saved Prefab baseline.");
			}
		} catch (const std::exception &exception) {
			error = std::string("The Prefab file was saved, but instance "
			                    "synchronization failed: ") + exception.what();
			return false;
		}

		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
