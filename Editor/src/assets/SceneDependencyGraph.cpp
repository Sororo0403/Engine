#include "assets/SceneDependencyGraph.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include <algorithm>
#include <format>
#include <functional>
#include <new>
#include <set>
#include <stdexcept>
#include <utility>

namespace {
/// <summary>
/// 遷移先やPrefabの読み込みに失敗した場合に参照元も示す
/// </summary>
std::string DescribeDependencyError(const std::filesystem::path &source,
                                    const SceneObject &object,
                                    SceneObjectId id,
                                    const std::filesystem::path &target,
                                    const std::exception &error) {
	return std::format(
	    "{} / {} (ID {}) references {}\n{}",
	    source.empty() ? "Startup scene" : PathUtils::ToUtf8(source),
	    object.name, id, PathUtils::ToUtf8(target), error.what());
}

struct Dependency {
	std::reference_wrapper<const std::filesystem::path> resolvedPath;
	SceneObjectId referringObject{};
};

std::vector<Dependency> RewriteDependencies(SceneDependencyGraph::Entry &entry,
                                            const auto &resolveCached,
                                            const auto &report) {
	std::vector<Dependency> dependencies;
	// 先に参照を書き換え、entries への追加で走査中の要素が無効になるのを防ぐ。
	for (auto &[id, object] : entry.objects) {
		SceneAssetReferences::RewriteSceneDependencies(object, [&](const auto &path) {
			try {
				const auto &resolved = resolveCached(path);
				dependencies.push_back({std::cref(resolved), id});
				return resolved;
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &error) {
				report(id, path, error);
				return path;
			}
		});
	}
	return dependencies;
}

} // namespace

void SceneDependencyGraph::Entry::RestoreScene(Scene &scene) const & {
	scene.ReplaceObjects(objects);
	ApplyEnvironment(scene);
}

void SceneDependencyGraph::Entry::RestoreScene(Scene &scene) && {
	scene.ReplaceObjects(std::move(objects));
	ApplyEnvironment(scene);
}

void SceneDependencyGraph::Entry::ApplyEnvironment(Scene &scene) const {
	scene.SetLighting(lighting);
}

std::vector<SceneDependencyGraph::Entry> SceneDependencyGraph::Read(
    Entry startup,
    const Resolve &resolve, const Load &load, const LoadPrefab &loadPrefab,
    const ReportIssue &reportIssue) {
	if (!resolve || !load || !loadPrefab)
		throw std::invalid_argument(
		    "Scene and Prefab dependency readers must be provided.");
	std::vector<Entry> entries;
	entries.push_back(std::move(startup));
	std::set<std::filesystem::path> loadedTargets;
	std::map<std::filesystem::path, std::filesystem::path> resolvedPaths;
	const auto resolveCached = [&](const std::filesystem::path &path)
	    -> const std::filesystem::path & {
		if (const auto cached = resolvedPaths.find(path); cached != resolvedPaths.end())
			return cached->second;
		return resolvedPaths.emplace(path, resolve(path)).first->second;
	};

	for (std::size_t i = 0; i < entries.size(); ++i) {
		const auto report = [&](SceneObjectId id, const auto &path,
		                        const std::exception &error) {
			const auto &source = entries[i];
			auto message = DescribeDependencyError(source.source, source.objects.at(id),
			                                       id, path, error);
			if (!reportIssue) {
				throw std::runtime_error(message);
			}
			reportIssue(std::move(message), source, id, path);
		};

		const auto dependencies = RewriteDependencies(entries[i], resolveCached, report);

		for (const auto &dependency : dependencies) {
			const auto &path = dependency.resolvedPath.get();
			if (loadedTargets.contains(path))
				continue;

			const bool alreadyLoaded = std::ranges::any_of(entries, [&](const auto &entry) {
				return !entry.source.empty() && PathUtils::IsSameFile(entry.source, path);
			});
			if (alreadyLoaded) {
				loadedTargets.insert(path);
				continue;
			}
			if (entries.size() >= kMaximumScenes)
				throw std::runtime_error(
				    "The scene/Prefab dependency graph exceeds 256 assets.");
			Scene target;
			const bool prefab = PrefabSerializer::IsPrefabPath(path);
			SceneObjectId counter = 0;

			try {
				if (prefab) {
					loadPrefab(path, target, counter);
				} else {
					load(path, target);
				}
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &error) {
				report(dependency.referringObject, path, error);
				continue;
			}
			loadedTargets.insert(path);
			entries.push_back({.source = path,
			                   .objects = std::move(target).TakeObjects(),
			                   .prefab = prefab,
			                   .nextSourceId = counter,
			                   .lighting = target.GetLighting()});
		}
	}

	return entries;
}
