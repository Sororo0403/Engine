#include "assets/AssetUsage.h"
#include "assets/AssetDependencies.h"
#include "graphics/material/MaterialAsset.h"
#include "files/OutputDirectory.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrefabSerializer.h"
#include "scene/ProjectDocument.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneDocument.h"
#include "scene/SceneSerializer.h"
#include "selection/EditorClipboard.h"

#include <Windows.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <json.hpp>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace {
constexpr std::string_view kAssetTypeSuffixes[]{".scene", ".prefab", ".clip", ".material"};
namespace fs = std::filesystem;
enum class Source { SCENE, PREFAB, MODEL, MATERIAL };
using DocumentVisitor = std::function<void(
    const fs::path &, Source, Scene &, SceneObjectId, std::string,
    const fs::path &)>;
using ModelVisitor = std::function<void(const fs::path &)>;
using PathMapping = std::function<fs::path(const fs::path &)>;
using PathMatch = std::function<bool(const fs::path &)>;
using ReferenceEdge = std::function<bool(const fs::path &, const fs::path &)>;

/// <summary>
/// ルートと同じ場所または配下の場合にだけ、ルート基準のパスを返す
/// </summary>
std::optional<fs::path> RelativeWithin(const fs::path &root,
                                      const fs::path &path) {
	try {
		return PathUtils::RelativeInside(root, path);
	} catch (const std::runtime_error &) {
		return std::nullopt;
	}
}

/// <summary>
/// 実行ファイル基準の参照や別名を、フォルダ配下のパスに揃える
/// </summary>
std::optional<fs::path> RelativeReference(const fs::path &root,
                                         const fs::path &path) {
	const auto absolute = PathUtils::ResolveFromExecutable(path);
	auto relative = RelativeWithin(root, absolute);

	if (!relative) {
		std::error_code error;
		const auto resolved = fs::weakly_canonical(absolute, error);

		if (!error) {
			relative = RelativeWithin(root, resolved);
		}
	}

	return relative;
}

/// <summary>
/// リンクやリダイレクトでない通常の項目を確認する
/// </summary>
void CheckOrdinaryAsset(const fs::path &path) {
	const auto attributes = GetFileAttributesW(path.c_str());

	if (attributes == INVALID_FILE_ATTRIBUTES ||
	    (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
		throw std::runtime_error(
		    "Cannot operate on a missing, linked or redirected item:\n" +
		    PathUtils::ToUtf8(path));
	}
}

/// <summary>
/// フォルダをまとめて操作する前に、配下にリンクがないことを確認する
/// </summary>
void ValidateFolderTree(const fs::path &folder) {
	CheckOrdinaryAsset(folder);

	for (const auto &entry : fs::recursive_directory_iterator(folder)) {
		CheckOrdinaryAsset(entry.path());
	}
}

/// <summary>
/// ファイル形式を保ったまま、同じフォルダで空いている複製名を探す
/// </summary>
fs::path DuplicateDestination(const fs::path &source, bool folder,
                              const fs::path &parent,
                              const AssetUsage::Paths &reserved,
                              std::wstring_view nameSuffix = L" Copy") {
	const auto available = [&](const fs::path &path) {
		return !fs::exists(fs::symlink_status(path)) &&
		       std::ranges::none_of(reserved, [&](const auto &other) {
			       return PathUtils::IsSameFile(path, other);
		       });
	};

	auto target = parent / source.filename();
	if (available(target)) {
		return target;
	}

	auto stem = folder ? source.filename() : source.stem();
	auto suffix = folder ? fs::path{} : source.extension();

	if (!folder && PathUtils::HasExtension(source, ".json") &&
	    std::ranges::any_of(kAssetTypeSuffixes, [&](std::string_view kind) {
	        return PathUtils::HasExtension(stem, kind);
	    })) {
		suffix = stem.extension().native() + suffix.native();
		stem = stem.stem();
	}

	for (std::size_t index = 1;; ++index) {
		auto name = stem.native();
		name += nameSuffix;

		if (index > 1) {
			name += L" " + std::to_wstring(index);
		}

		name += suffix.native();

		if (!PathUtils::IsValidFileName(name)) {
			throw std::runtime_error("The generated copy name is too long or invalid.");
		}

		auto candidate = parent / name;

		if (available(candidate)) {
			return candidate;
		}
	}
}

std::string ReadText(const fs::path &path) {
	std::ifstream input(path, std::ios::binary);

	if (!input) {
		throw std::runtime_error("Could not read " + PathUtils::ToUtf8(path));
	}

	input.exceptions(std::ios::badbit);
	return {std::istreambuf_iterator<char>(input), {}};
}

/// <summary>
/// 任意の名前で保存したシーンを通常のJSON設定ファイルと区別する
/// </summary>
bool IsSceneFile(const fs::path &path) {
	if (PathUtils::HasExtension(path.stem(), ".scene")) {
		return true;
	}

	std::ifstream input(path, std::ios::binary);

	if (!input) {
		throw std::runtime_error("Could not read " + PathUtils::ToUtf8(path));
	}

	const auto data = nlohmann::json::parse(input, nullptr, false);
	return data.is_object() && data.contains("format") &&
	       data.at("format") == "EngineScene";
}
class ReferenceScanner {
	using Kind = SceneAssetReferences::Kind;

  public:
	ReferenceScanner(const PathMatch &match, const DocumentVisitor &documentVisitor,
	                 const ModelVisitor &modelVisitor, const ReferenceEdge &edgeVisitor,
	                 fs::path *failure)
	    : matches(match), visit(documentVisitor), visitModel(modelVisitor),
	      recordEdge(edgeVisitor), failurePath(failure) {}

	void InspectOpenScene(const Scene &scene, const fs::path &scenePath,
	                      const fs::path &startup, const EditorHistory *history) {
		if (!visit && matches(scenePath)) {
			usages.push_back({"Open scene: " + PathUtils::ToUtf8(scenePath)});
		}

		if (!visit && matches(startup)) {
			usages.push_back({"Project startup scene (project.json): " +
			                  PathUtils::ToUtf8(startup)});
		}

		const auto openLabel = scenePath.empty()
		                           ? "Open scene (unsaved)"
		                           : "Open scene: " + PathUtils::ToUtf8(scenePath);
		Check(openLabel, [&] { Inspect(scene, openLabel, {}, {}); }, scenePath);
		InspectHistory(history);
		if (!scenePath.empty()) {
			Check(openLabel, [&] { Schedule(scenePath, Source::SCENE); }, scenePath);
		}
	}

	void SearchDirectory(const fs::path &searchRoot) {
		Check(PathUtils::ToUtf8(searchRoot), [&] {
			const fs::recursive_directory_iterator end;

			for (fs::recursive_directory_iterator it(searchRoot); it != end; ++it) {
				const auto &path = it->path();

				if (!visit && !recordEdge && it->is_directory() && matches(path)) {
					it.disable_recursion_pending();
					continue;
				}

				if (!it->is_regular_file() || (!visit && !recordEdge && matches(path))) {
					continue;
				}

				Check(PathUtils::ToUtf8(path), [&] { ScheduleFile(path); }, path);
			}
		}, searchRoot);
	}

	void InspectPending(const fs::path &scenePath) {
		for (std::size_t i = 0; i < pending.size(); ++i) {
			const auto [path, source] = pending[i];
			const auto label = PathUtils::ToUtf8(path);

			Check(label, [&] {
				if (source == Source::MODEL || source == Source::MATERIAL)
					InspectFileDependencies(path, source, label);
				else
					InspectDocument(path, source, label, scenePath);
			}, path);
		}
	}

	std::vector<AssetUsage::Reference> TakeReferences() {
		std::ranges::sort(usages, {}, &AssetUsage::Reference::message);
		const auto duplicates =
		    std::ranges::unique(usages, {}, &AssetUsage::Reference::message);
		usages.erase(duplicates.begin(), duplicates.end());
		return std::move(usages);
	}

  private:
	const PathMatch &matches;
	const DocumentVisitor &visit;
	const ModelVisitor &visitModel;
	const ReferenceEdge &recordEdge;
	fs::path *failurePath;
	std::vector<AssetUsage::Reference> usages;
	std::set<std::pair<fs::path, Source>> scheduled;
	std::vector<std::pair<fs::path, Source>> pending;

	void Check(const std::string &label, const auto &operation, const fs::path &location = {}) {
		try {
			operation();
		} catch (const std::exception &error) {
			usages.push_back({.message = "Could not check " + label + "\n" + error.what(),
			                  .sourcePath = location});
			if (failurePath && failurePath->empty() && !location.empty()) {
				*failurePath = location;
			}
		}
	}

	void Schedule(const fs::path &path, Source source) {
		if (!recordEdge && matches(path) && (!visit || source == Source::MODEL)) {
			return;
		}

		const auto absolute = PathUtils::ResolveFromExecutable(path);

		if (!fs::is_regular_file(absolute)) {
			return;
		}

		auto file = fs::canonical(absolute);

		if (scheduled.emplace(file, source).second) {
			pending.emplace_back(std::move(file), source);
		}
	}

	void ScheduleReference(const fs::path &path, Kind kind) {
		switch (kind) {
		case Kind::PREFAB:
			Schedule(path, Source::PREFAB);
			break;
		case Kind::SCENE:
			Schedule(path, Source::SCENE);
			break;
		case Kind::MODEL:
			if (PathUtils::IsModelFile(path)) {
				Schedule(path, Source::MODEL);
			}
			break;
		case Kind::ASSET:
			if (MaterialSerializer::IsPath(path))
				Schedule(path, Source::MATERIAL);
			break;
		}
	}

	static void InspectObject(const SceneObject &object, const std::string &label,
	                          const auto &reference) {
		SceneAssetReferences::Visit(object, reference);
		if (object.prefabLink && !object.prefabLink->asset.empty()) {
			reference(object.prefabLink->asset, Kind::PREFAB);
			Scene baseline;
			if (!SceneSerializer::Deserialize(baseline, object.prefabLink->baseline)) {
				throw std::runtime_error("Could not read Prefab baseline in " + label);
			}
			for (const auto &[sourceId, original] : baseline.GetObjects()) {
				(void)sourceId;
				SceneAssetReferences::Visit(original, reference);
			}
		}
	}

	void Inspect(const Scene &document, const std::string &label, const fs::path &source,
	             const fs::path &openPath, const fs::path &sourcePath = {}) {
		for (const auto &[id, object] : document.GetObjects()) {
			const auto reference = [&](const fs::path &path, Kind kind) {
				if (matches(path)) {
					if (!visit && (!recordEdge || !recordEdge(source, path))) {
						usages.push_back({
						    std::format("{} / {} (ID {}) -> {}", label, object.name,
						                id, PathUtils::ToUtf8(path)),
						    openPath, id, source.empty(), sourcePath});
					}
				} else {
					ScheduleReference(path, kind);
				}
			};
			InspectObject(object, label, reference);
		}
	}

	void InspectHistory(const EditorHistory *history) {
		if (history) {
			const std::string label = "Undo / Redo history";
			Check(label, [&] {
				std::set<std::pair<fs::path, Kind>> seen;
				history->VisitStoredObjects([&](const SceneObject &object) {
					InspectObject(object, label, [&](const auto &path, Kind kind) {
						if (!seen.emplace(path, kind).second) {
							return;
						}
						if (matches(path)) {
							usages.push_back({label + " -> " + PathUtils::ToUtf8(path)});
						} else {
							ScheduleReference(path, kind);
						}
					});
				});
			});
		}
	}

	void ScheduleFile(const fs::path &path) {
		if (PrefabSerializer::IsPrefabPath(path)) {
			Schedule(path, Source::PREFAB);
		} else if (PathUtils::IsModelFile(path)) {
			Schedule(path, Source::MODEL);
		} else if (MaterialSerializer::IsPath(path)) {
			Schedule(path, Source::MATERIAL);
		} else if (PathUtils::HasExtension(path, ".json") &&
		           IsSceneFile(path)) {
			Schedule(path, Source::SCENE);
		}
	}

	void InspectFileDependencies(const fs::path &path, Source source, const std::string &label) {
		if (visitModel) {
			visitModel(path);
			return;
		}

		const auto files = source == Source::MATERIAL
		    ? AssetDependencies::MaterialFiles(path)
		    : AssetDependencies::ModelFiles(path);
		for (const auto &file : files) {
			if (matches(file) && !PathUtils::IsSameFile(path, file) &&
			    (!recordEdge || !recordEdge(path, file))) {
				usages.push_back({(source == Source::MATERIAL ? "Material: " : "Model: ") + label + " -> " +
				                  PathUtils::ToUtf8(file), {}, 0, false,
				                  path});
			}
		}
	}

	void InspectDocument(const fs::path &path, Source source, const std::string &label,
	                     const fs::path &scenePath) {
		Scene document;
		std::string error;
		auto original = ReadText(path);
		SceneObjectId nextSourceId = 0;
		fs::path projectRoot;
		const bool loaded = source == Source::PREFAB
		                        ? PrefabSerializer::Deserialize(
		                              original, path, document, error,
		                              &nextSourceId)
		                        : SceneSerializer::Deserialize(
		                              document, original, path, &projectRoot, &error);

		if (!loaded) {
			throw std::runtime_error(
			    error.empty() ? "Could not read the scene." : error);
		}

		const bool canOpen =
		    !visit && source == Source::SCENE &&
		    (scenePath.empty() || !PathUtils::IsSameFile(path, scenePath));
		Inspect(document, label, path, canOpen ? path : fs::path{},
		        source == Source::PREFAB ? path : fs::path{});

		if (visit) {
			visit(path, source, document, nextSourceId, std::move(original),
			      projectRoot);
		}
	}
};

std::vector<AssetUsage::Reference> Scan(
    const PathMatch &matches, const std::filesystem::path &searchRoot,
    const Scene &scene, const std::filesystem::path &scenePath,
    const std::filesystem::path &startup, const DocumentVisitor &visit = {},
    const ModelVisitor &visitModel = {}, const ReferenceEdge &recordEdge = {},
    const EditorHistory *history = nullptr, fs::path *failurePath = nullptr) {
	ReferenceScanner scanner(matches, visit, visitModel, recordEdge, failurePath);
	scanner.InspectOpenScene(scene, scenePath, startup, history);
	scanner.SearchDirectory(searchRoot);
	scanner.InspectPending(scenePath);
	return scanner.TakeReferences();
}

struct ReferenceRewrite {
	explicit ReferenceRewrite(const PathMapping &map) : map(map) {}

	const PathMapping &map;
	bool changed = false;

	fs::path operator()(const fs::path &path) {
		auto updated = map(path);

		if (updated.empty()) {
			return path;
		}

		changed = true;
		return updated;
	}
};

/// <summary>
/// 直接参照とPrefabインスタンスの基準データに新しいパスを反映する
/// </summary>
bool RewriteObject(SceneObject &object, const PathMapping &map) {
	ReferenceRewrite replace{map};
	SceneAssetReferences::Rewrite(object, std::ref(replace));

	if (object.prefabLink && !object.prefabLink->asset.empty()) {
		auto &link = *object.prefabLink;
		link.asset = replace(link.asset);
		Scene baseline;

		if (!SceneSerializer::Deserialize(baseline, link.baseline)) {
			throw std::runtime_error("Could not read a Prefab baseline.");
		}

		ReferenceRewrite replaceBaseline{map};
		SceneAssetReferences::Rewrite(baseline, std::ref(replaceBaseline));

		if (replaceBaseline.changed && !SceneSerializer::Serialize(baseline, link.baseline)) {
			throw std::runtime_error("Could not update a Prefab baseline.");
		}

		return replace.changed || replaceBaseline.changed;
	}

	return replace.changed;
}

bool Rewrite(Scene &scene, const PathMapping &map) {
	bool changed = false;
	for (const auto &[id, object] : scene.GetObjects()) {
		(void)object;
		changed |= RewriteObject(*scene.FindObject(id), map);
	}
	return changed;
}

struct Edit {
	fs::path path;
	std::string before;
	std::string after;
};
/// <summary>
/// Assets配下の通常項目を確認し、別名やルート自体の操作を防ぐ
/// </summary>
fs::path EditableAsset(const fs::path &source, const fs::path &root) {
	if (!source.is_absolute() || source.native().find(L'\0') != std::wstring::npos) {
		throw std::runtime_error("Choose an item inside editable Assets.");
	}

	CheckOrdinaryAsset(source);
	auto resolved = fs::canonical(source);
	const auto relative = PathUtils::RelativeInside(root, resolved);

	if (relative.empty() ||
	    PathUtils::RelativeInside(root, source.lexically_normal()) != relative) {
		throw std::runtime_error("Choose an item inside Assets without using a redirected path.");
	}

	return resolved;
}

using CopyEntry = std::function<void(const fs::path &, const fs::path &,
                                     OutputDirectory &)>;

void CopyAsset(const fs::path &source, const fs::path &destination,
               OutputDirectory &output, const CopyEntry &copyEntry) {
	output.OpenExisting(destination.parent_path());
	const auto name = destination.filename();

	if (!fs::is_directory(source)) {
		copyEntry(source, name, output);
		return;
	}

	output.CreateSubdirectory(name);

	for (const auto &entry : fs::recursive_directory_iterator(source)) {
		CheckOrdinaryAsset(entry.path());
		const auto copy = name / PathUtils::RelativeInside(source, entry.path());

		if (entry.is_directory()) {
			output.CreateSubdirectory(copy);
		} else {
			copyEntry(entry.path(), copy, output);
		}
	}
}

struct MoveEntry {
	fs::path from, to;
	bool folder{};
};
/// <summary>
/// モデル内部の相対参照が、移動先または複製先で有効か確認する
/// </summary>
void CheckModelRelocation(const fs::path &model, const PathMapping &map,
                          bool copying) {
	const auto movedModel = map(model);
	const auto newParent =
	    movedModel.empty() ? model.parent_path() : movedModel.parent_path();
	std::vector<fs::path> absoluteReferences;

	const auto dependencies = MaterialSerializer::IsPath(model)
	    ? AssetDependencies::MaterialFiles(model)
	    : AssetDependencies::ModelFiles(model, &absoluteReferences);
	for (const auto &file : dependencies) {
		if (PathUtils::IsSameFile(model, file)) {
			continue;
		}

		const auto movedFile = map(file);
		if (movedFile.empty() && newParent == model.parent_path()) {
			continue;
		}

		const auto relative =
		    file.lexically_normal().lexically_relative(model.parent_path());
		const bool absolute = std::ranges::find(absoluteReferences, file) !=
		                      absoluteReferences.end();

		const bool resolves =
		    absolute ? copying || movedFile.empty()
		             : !relative.empty() &&
		                   PathUtils::IsSameFile(
		                       movedFile.empty() ? file : movedFile,
		                       newParent / relative);

		if (!resolves &&
		    (!copying || relative.empty() ||
		     !PathUtils::IsSameFile(file, newParent / relative))) {
			throw std::runtime_error(
			    "This operation would break an external dependency:\n" +
			    PathUtils::ToUtf8(file));
		}
	}
}

std::vector<AssetUsage::Reference> OrderForRemoval(
    const std::vector<MoveEntry> &items,
    const std::vector<std::set<std::size_t>> &edges,
    AssetUsage::Paths &ordered) {
	std::vector<std::size_t> incoming(items.size());
	for (const auto &targetsOfItem : edges) {
		for (const auto target : targetsOfItem) {
			++incoming[target];
		}
	}

	// 途中で停止しても、残った項目が先に移動した素材を参照しない順にする。
	while (ordered.size() < items.size()) {
		const auto next = std::ranges::find(incoming, std::size_t{0});
		if (next == incoming.end()) {
			ordered.clear();
			return {{"The selected items reference each other in a cycle. "
			         "Clear the references before moving them to the Recycle Bin."}};
		}

		const auto index = static_cast<std::size_t>(next - incoming.begin());
		ordered.push_back(items[index].from);
		*next = items.size();
		for (const auto target : edges[index]) {
			--incoming[target];
		}
	}

	return {};
}

} // namespace

std::vector<AssetUsage::Reference> AssetUsage::Find(
    std::span<const fs::path> targets, const fs::path &searchRoot,
    const Scene &scene, const fs::path &scenePath, const fs::path &startup,
    Paths *ordered, const EditorHistory *history) {
	std::vector<MoveEntry> items;

	for (const auto &target : targets) {
		const bool folder = fs::is_directory(target);
		if (folder) {
			ValidateFolderTree(target);
		}

		items.push_back({fs::canonical(target), {}, folder});
	}

	const auto owner = [&](const fs::path &path) -> std::size_t {
		if (!path.empty()) {
			for (std::size_t i = 0; i < items.size(); ++i) {
				const auto &item = items[i];
				if (item.folder ? RelativeReference(item.from, path).has_value()
				                : PathUtils::IsSameFile(item.from, path)) {
					return i;
				}
			}
		}
		return items.size();
	};
	std::vector<std::set<std::size_t>> edges(items.size());
	const auto record = [&](const fs::path &source, const fs::path &target) {
		const auto from = owner(source);
		if (from == items.size()) {
			return false;
		}

		const auto to = owner(target);
		if (ordered && from != to && to < items.size()) {
			edges[from].insert(to);
		}
		return true;
	};

	auto issues = Scan([&](const auto &path) { return owner(path) < items.size(); },
	                   searchRoot, scene, scenePath, startup, {}, {},
	                   items.size() > 1 ? ReferenceEdge(record) : ReferenceEdge{}, history);
	if (!ordered) {
		return issues;
	}
	ordered->clear();
	if (!issues.empty()) {
		return issues;
	}

	return OrderForRemoval(items, edges, *ordered);
}

namespace {
struct OriginalAsset {
	fs::path path;
	bool folder{};
};

struct CopyPlan {
	std::vector<OriginalAsset> originals;
	AssetUsage::Paths copies;
};

CopyPlan MakeCopyPlan(std::span<const fs::path> sources, const fs::path &destination,
                      const fs::path &root) {
	CopyPlan plan;
	plan.originals.reserve(sources.size());
	plan.copies.reserve(sources.size());

	if (!destination.is_absolute() ||
	    destination.native().find(L'\0') != std::wstring::npos) {
		throw std::runtime_error("Choose a destination folder inside Assets.");
	}

	const auto directory = fs::canonical(destination);
	if (!fs::is_directory(directory) ||
	    PathUtils::RelativeInside(root, destination.lexically_normal()) !=
	        PathUtils::RelativeInside(root, directory)) {
		throw std::runtime_error("Choose an ordinary destination folder.");
	}

	for (const auto &source : sources) {
		auto path = EditableAsset(source, root);
		const bool folder = fs::is_directory(path);
		plan.originals.push_back({std::move(path), folder});
	}

	for (const auto &[source, folder] : plan.originals) {
		if (folder &&
		    std::ranges::any_of(plan.originals, [&](const auto &other) {
			    return other.path != source && RelativeWithin(source, other.path).has_value();
		    })) {
			throw std::runtime_error("Select a folder or its contents, not both.");
		}
	}

	for (const auto &[source, folder] : plan.originals) {
		if (folder && RelativeWithin(source, directory)) {
			throw std::runtime_error("Choose a destination outside the source folder.");
		}

		plan.copies.push_back(DuplicateDestination(source, folder, directory, plan.copies));
	}
	return plan;
}

bool CopyPrefabWithReferences(const fs::path &file, const fs::path &relative,
                              const fs::path &copiedFile, bool rebase,
                              const PathMapping &map, OutputDirectory &output) {
	Scene prefab;
	SceneObjectId nextId = 0;
	std::string issue;
	if (!PrefabSerializer::Load(file, prefab, issue, &nextId)) {
		if (!rebase)
			return false;
		throw std::runtime_error("Could not copy Prefab: " + issue);
	}
	if (!Rewrite(prefab, map) && !rebase)
		return false;
	std::string text;
	if (!PrefabSerializer::Serialize(prefab, std::nullopt, copiedFile, text, issue, nextId))
		throw std::runtime_error("Could not copy Prefab: " + issue);
	output.Text(relative, text);
	return true;
}

bool CopySceneWithReferences(const fs::path &file, const fs::path &relative,
                             const fs::path &copiedFile, const fs::path &projectRoot,
                             bool rebase, const PathMapping &map, OutputDirectory &output) {
	Scene scene;
	fs::path savedRoot;
	if (!SceneSerializer::Deserialize(scene, ReadText(file), file, &savedRoot)) {
		if (!rebase)
			return false;
		throw std::runtime_error("Could not copy scene: " + PathUtils::ToUtf8(file));
	}
	if (!Rewrite(scene, map) && !rebase)
		return false;
	std::string text;
	if (!SceneSerializer::SerializeForFile(scene, text, copiedFile,
	                                      savedRoot.empty() ? projectRoot : savedRoot))
		throw std::runtime_error("Could not copy scene: " + PathUtils::ToUtf8(file));
	output.Text(relative, text);
	return true;
}

void CopyWithRebasedReferences(const fs::path &file, const fs::path &relative,
                               const fs::path &copiedFile, const fs::path &projectRoot,
                               bool rebase, const PathMapping &map, OutputDirectory &output) {
	if (PathUtils::IsModelFile(file) || MaterialSerializer::IsPath(file)) {
		if (rebase)
			CheckModelRelocation(file, map, true);
	} else if (PrefabSerializer::IsPrefabPath(file)) {
		if (CopyPrefabWithReferences(file, relative, copiedFile, rebase, map, output))
			return;
	} else if (PathUtils::HasExtension(file, ".json") && IsSceneFile(file)) {
		if (CopySceneWithReferences(file, relative, copiedFile, projectRoot, rebase, map, output))
			return;
	}
	output.Copy(file, relative);
}
} // namespace

AssetUsage::Paths AssetUsage::CopyTo(std::span<const fs::path> sources,
                                    const fs::path &destination,
                                    const fs::path &assetRoot,
                                    const fs::path &projectRoot,
                                    std::string &error) {
	std::vector<std::unique_ptr<OutputDirectory>> outputs;

	try {
		if (!assetRoot.is_absolute() || sources.empty()) {
			throw std::runtime_error("Choose items inside editable Assets.");
		}

		const auto root = fs::canonical(assetRoot);
		auto [originals, copies] = MakeCopyPlan(sources, destination, root);

		const PathMapping map = [&](const fs::path &path) -> fs::path {
			for (std::size_t i = 0; i < originals.size(); ++i) {
				const auto &[source, folder] = originals[i];
				if (folder) {
					const auto relative = RelativeReference(source, path);
					if (relative) {
						return relative->empty() ? copies[i] : copies[i] / *relative;
					}
				} else if (PathUtils::IsSameFile(source, path)) {
					return copies[i];
				}
			}
			return {};
		};

		for (std::size_t i = 0; i < originals.size(); ++i) {
			const auto &source = originals[i].path;
			const auto &target = copies[i];
			const bool rebase = !PathUtils::IsSameFile(source.parent_path(), target.parent_path());
			outputs.push_back(std::make_unique<OutputDirectory>());
			CopyAsset(source, target, *outputs.back(),
			          [&](const fs::path &file, const fs::path &relative,
			              OutputDirectory &output) {
				          CopyWithRebasedReferences(file, relative, target.parent_path() / relative,
				                                    projectRoot, rebase, map, output);
			          });
		}

		for (auto &output : outputs) {
			output->Complete();
		}

		error.clear();
		return copies;
	} catch (const std::exception &failure) {
		error = failure.what();

		for (auto it = outputs.rbegin(); it != outputs.rend(); ++it) {
			error += (*it)->Cleanup();
		}

		return {};
	}
}

AssetUsage::Moves AssetUsage::FindAvailableMoveDestinations(const Moves &moves,
                                                           std::string &error) {
	try {
		Moves result;
		Paths reserved;
		// 衝突する名前に連番を付けるとき、別の移動で使う名前も避ける。
		Paths requested;
		result.reserve(moves.size());
		requested.reserve(moves.size());
		for (const auto &[source, destination] : moves) {
			requested.push_back(destination);
		}
		for (const auto &[source, destination] : moves) {
			auto target = destination;
			if (fs::exists(fs::symlink_status(target)) ||
			    std::ranges::any_of(reserved, [&](const auto &path) {
				    return PathUtils::IsSameFile(path, target);
			    })) {
				target = DuplicateDestination(destination, fs::is_directory(source),
				                              destination.parent_path(), requested, L" Moved");
				requested.push_back(target);
			}
			reserved.push_back(target);
			result.emplace_back(source, std::move(target));
		}
		error.clear();
		return result;
	} catch (const std::exception &failure) {
		error = failure.what();
		return {};
	}
}

namespace {
void RequireMatchingFileType(const fs::path &from, const fs::path &to) {
	if (!PathUtils::HasExtension(to, PathUtils::ToUtf8(from.extension()))) {
		throw std::runtime_error("Keep the original file extension.");
	}

	const auto sourceStem = from.stem();
	const auto targetStem = to.stem();
	const bool fromJson = PathUtils::HasExtension(from, ".json");
	for (const auto suffix : kAssetTypeSuffixes) {
		if (suffix == ".material" && !fromJson)
			continue;
		if (PathUtils::HasExtension(sourceStem, suffix) &&
		    !PathUtils::HasExtension(targetStem, suffix)) {
			throw std::runtime_error("Keep the original file type suffix.");
		}
	}
}

std::vector<MoveEntry> MakeMoveEntries(const AssetUsage::Moves &moves, const fs::path &assets,
                                       fs::path &failurePath, bool *nameConflict) {
	std::vector<MoveEntry> items;
	for (const auto &[source, destination] : moves) {
		if (!destination.is_absolute() ||
		    destination.native().find(L'\0') != std::wstring::npos ||
		    !PathUtils::IsValidFileName(destination.filename())) {
			throw std::runtime_error("Choose a valid asset destination.");
		}

		auto from = EditableAsset(source, assets);
		const bool folder = fs::is_directory(from);
		const auto parent = fs::canonical(destination.parent_path());
		PathUtils::RelativeInside(assets, parent);

		if (!fs::is_directory(parent) ||
		    PathUtils::RelativeInside(assets, destination.parent_path().lexically_normal()) !=
		        PathUtils::RelativeInside(assets, parent)) {
			throw std::runtime_error("Choose an ordinary destination folder.");
		}

		auto to = parent / destination.filename();
		if (from == to) {
			continue;
		}

		if (folder) {
			ValidateFolderTree(from);
		} else {
			RequireMatchingFileType(from, to);
		}

		if (fs::exists(fs::symlink_status(to)) ||
		    std::ranges::any_of(items, [&](const auto &item) {
			    return PathUtils::IsSameFile(item.to, to);
		    })) {
			failurePath = to;
			if (nameConflict) {
				*nameConflict = true;
			}
			throw std::runtime_error("A file or folder already uses that name: " +
			                         PathUtils::ToUtf8(to));
		}

		items.push_back({std::move(from), std::move(to), folder});
	}
	return items;
}

void RequireDisjointMoves(const std::vector<MoveEntry> &items) {
	for (const auto &item : items) {
		const bool overlaps = std::ranges::any_of(items, [&](const auto &other) {
			return (&item != &other && PathUtils::IsSameFile(item.from, other.from)) ||
			       (other.folder &&
			        (RelativeWithin(other.from, item.to.parent_path()) ||
			         (&item != &other && RelativeWithin(other.from, item.from))));
		});
		if (overlaps)
			throw std::runtime_error("A selected folder contains another source or the destination.");
	}
}

fs::path MapMovePath(const std::vector<MoveEntry> &items, const fs::path &path) {
	if (path.empty()) {
		return {};
	}

	for (const auto &item : items) {
		if (item.folder) {
			const auto relative = RelativeReference(item.from, path);
			if (relative) {
				return relative->empty() ? item.to : item.to / *relative;
			}
		} else if (PathUtils::IsSameFile(item.from, path)) {
			return item.to;
		}
	}

	return {};
}

std::vector<AssetUsage::Reference> PrepareReferenceEdits(
    const SceneDocument &document, const fs::path &startup, const PathMapping &map,
    const fs::path &root, const fs::path &projectRoot, const fs::path &movedOpen,
    std::vector<Edit> &edits, std::string &liveSavedText, bool &refreshSavedText,
    fs::path &failurePath) {
	const auto &scenePath = document.GetFilePath();
	const auto checkModel = [&](const fs::path &model) {
		CheckModelRelocation(model, map, false);
	};
	return Scan(
	    [](const auto &) { return false; }, root, document.GetScene(),
	    scenePath, startup,
	    [&](const fs::path &path, Source kind, Scene &scene,
	        SceneObjectId nextId, std::string original,
	        const fs::path &savedRoot) {
		    const bool changed = Rewrite(scene, map);
		    const auto movedPath = map(path);
		    const bool rebase = !movedPath.empty() &&
		                        movedPath.parent_path() != path.parent_path();
		    const bool open =
		        !scenePath.empty() && PathUtils::IsSameFile(scenePath, path);

		    if ((changed || !movedOpen.empty()) && open &&
		        !document.MatchesSavedText(original)) {
			    throw std::runtime_error("The open scene changed outside the editor.");
		    }

		    if (!changed && !rebase) {
			    return;
		    }

		    PathUtils::RelativeInside(root, path);
		    const auto &target = movedPath.empty() ? path : movedPath;
		    std::string updated, issue;
		    const bool serialized =
		        kind == Source::PREFAB
		            ? PrefabSerializer::Serialize(scene, std::nullopt, target,
		                                              updated, issue, nextId)
		            : SceneSerializer::SerializeForFile(
		                  scene, updated, target,
		                  savedRoot.empty() ? projectRoot : savedRoot);

		    if (!serialized) {
			    throw std::runtime_error("Could not update references. " + issue);
		    }

		    if (open) {
			    liveSavedText = updated;
			    refreshSavedText = true;
		    }

		    edits.push_back({path, std::move(original), std::move(updated)});
	    }, checkModel, {}, nullptr, &failurePath);
}

void ApplyFileMoves(const std::vector<MoveEntry> &items, std::vector<Edit> &edits,
                    const PathMapping &map, std::size_t &moved, std::size_t &applied,
                    std::string &error, fs::path &failurePath, bool *nameConflict) {
	for (auto &edit : edits) {
		if (ReadText(edit.path) != edit.before) {
			throw std::runtime_error("A referencing file changed during the operation.");
		}

		if (auto movedPath = map(edit.path); !movedPath.empty()) {
			edit.path = std::move(movedPath);
		}
	}

	for (const auto &item : items) {
		if (!MoveFileW(item.from.c_str(), item.to.c_str())) {
			const auto code = GetLastError();
			const bool conflict = code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS;
			failurePath = conflict ? item.to : item.from;
			if (nameConflict) {
				*nameConflict = conflict;
			}
			throw std::runtime_error(std::format(
			    "Could not move {} to {} (Windows error {}).",
			    PathUtils::ToUtf8(item.from), PathUtils::ToUtf8(item.to), code));
		}

		++moved;
	}

	for (const auto &edit : edits) {
		if (ReadText(edit.path) != edit.before ||
		    !FileUtils::WriteTextAtomically(edit.path, edit.after, error)) {
			throw std::runtime_error("Could not update " +
			                         PathUtils::ToUtf8(edit.path) + "\n" + error);
		}

		++applied;
	}
}

void RollbackMoves(const std::vector<MoveEntry> &items, std::size_t moved,
                   const std::vector<Edit> &edits, std::size_t applied,
                   std::string &error, bool *nameConflict) {
	bool rollbackFailed = false;
	const auto appliedEdits = std::span{edits}.first(applied);
	for (auto it = appliedEdits.rbegin(); it != appliedEdits.rend(); ++it) {
		const auto &edit = *it;
		try {
			std::string issue;
			if (ReadText(edit.path) != edit.after) {
				rollbackFailed = true;
				error += "\nCould not restore references in " + PathUtils::ToUtf8(edit.path) +
				         ": the file changed after the references were updated.";
			} else if (!FileUtils::WriteTextAtomically(edit.path, edit.before, issue)) {
				rollbackFailed = true;
				error += "\nCould not restore references in " + PathUtils::ToUtf8(edit.path) +
				         ": " + issue;
			}
		} catch (const std::exception &failure) {
			rollbackFailed = true;
			error += "\nCould not restore references in " + PathUtils::ToUtf8(edit.path) +
			         ": " + failure.what();
		}
	}

	while (moved != 0) {
		const auto &item = items[--moved];
		if (!MoveFileW(item.to.c_str(), item.from.c_str())) {
			rollbackFailed = true;
			const auto code = GetLastError();
			error += std::format("\nCould not move {} back to {} (Windows error {}).",
			                     PathUtils::ToUtf8(item.to), PathUtils::ToUtf8(item.from), code);
		}
	}

	if (rollbackFailed && nameConflict) {
		*nameConflict = false;
	}
}
} // namespace

bool AssetUsage::Relocate(const Moves &moves, const fs::path &assetRoot,
                          SceneDocument &document, ProjectDocument &project,
                          std::string &error, fs::path &failurePath,
                          EditorClipboard &clipboard, bool *nameConflict) {
	failurePath.clear();
	if (nameConflict) {
		*nameConflict = false;
	}

	std::vector<Edit> edits;
	std::vector<MoveEntry> items;
	std::size_t applied = 0, moved = 0;

	try {
		if (!assetRoot.is_absolute() || moves.empty()) {
			throw std::runtime_error("Choose items inside editable Assets.");
		}

		const auto assets = fs::canonical(assetRoot);

		items = MakeMoveEntries(moves, assets, failurePath, nameConflict);

		RequireDisjointMoves(items);

		if (items.empty()) {
			error.clear();
			return true;
		}

		const PathMapping map = [&](const fs::path &path) { return MapMovePath(items, path); };

		const auto &projectRoot = project.GetRoot();
		const auto &root = projectRoot.empty() ? assets : projectRoot;
		const auto startup = project.GetStartupScene();
		const auto &scenePath = document.GetFilePath();
		auto movedOpen = map(scenePath);
		const auto movedStartup = map(startup);
		Scene live;
		live.CopyFrom(document.GetScene());
		Rewrite(live, map);
		auto history = document.GetHistory().PrepareAssetRewrite(
		    [&](SceneObject &object) { RewriteObject(object, map); });
		std::optional<EditorClipboard> updatedClipboard;
		if (clipboard.HasObjects()) {
			updatedClipboard.emplace(clipboard);
			updatedClipboard->RewriteAssets(
			    [&](SceneObject &object) { RewriteObject(object, map); });
		}
		std::string liveSavedText;
		bool refreshSavedText = false;

		const auto issues = PrepareReferenceEdits(
		    document, startup, map, root, projectRoot, movedOpen, edits, liveSavedText,
		    refreshSavedText, failurePath);

		if (!issues.empty()) {
			error = std::accumulate(issues.begin(), issues.end(),
			                        std::string{"Could not move or rename the asset."},
			                        [](std::string message, const auto &issue) {
			                        message += '\n';
			                        message += issue.message;
			                        return message;
			                        });
			return false;
		}

		if (movedOpen.empty()) {
			movedOpen = scenePath;
		}

		ApplyFileMoves(items, edits, map, moved, applied, error, failurePath, nameConflict);

		if (!movedStartup.empty() &&
		    !project.Save(project.GetGameConfig(), movedStartup, error)) {
			throw std::runtime_error("Could not update the startup scene.\n" + error);
		}

		document.ApplyAssetRename(live, std::move(movedOpen),
		                          refreshSavedText ? &liveSavedText : nullptr,
		                          std::move(history));
		if (updatedClipboard) {
			static_assert(std::is_nothrow_move_assignable_v<EditorClipboard>);
			clipboard = std::move(*updatedClipboard);
		}
		error.clear();
		return true;
	} catch (const std::exception &failure) {
		error = failure.what();
	}

	RollbackMoves(items, moved, edits, applied, error, nameConflict);
	return false;
}
