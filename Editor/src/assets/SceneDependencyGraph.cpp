#include "assets/SceneDependencyGraph.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include <algorithm>
#include <format>
#include <new>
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
} // namespace

std::vector<SceneDependencyGraph::Entry> SceneDependencyGraph::Read(
    Entry startup,
    const Resolve &resolve, const Load &load, const LoadPrefab &loadPrefab,
    const ReportIssue &reportIssue) {
	if (!resolve || !load)
		throw std::invalid_argument(
		    "Scene dependency readers must be provided.");
	std::vector<Entry> entries;
	entries.push_back(std::move(startup));
	std::map<std::filesystem::path, std::size_t> loadedTargets;
	std::map<std::filesystem::path, std::filesystem::path> resolvedPaths;

	for (std::size_t i = 0; i < entries.size(); ++i) {
		std::vector<std::pair<const std::filesystem::path *, SceneObjectId>> targets;
		const auto report = [&](SceneObjectId id, const auto &path,
		                        const std::exception &error) {
			auto message = DescribeDependencyError(entries[i].source, entries[i].objects.at(id),
			                                       id, path, error);
			if (!reportIssue) {
				throw std::runtime_error(message);
			}
			reportIssue(std::move(message), entries[i], id, path);
		};

		for (auto &[id, object] : entries[i].objects) {
			const auto addTarget = [&](std::filesystem::path &path) {
				try {
					auto cached = resolvedPaths.find(path);
					if (cached == resolvedPaths.end()) {
						cached = resolvedPaths.emplace(path, resolve(path)).first;
					}
					path = cached->second;
					targets.emplace_back(&cached->second, id);
				} catch (const std::bad_alloc &) {
					throw;
				} catch (const std::exception &error) {
					report(id, path, error);
				}
			};
			if (object.script)
				for (auto *bindings :
				     {&object.script->prefabs, &object.script->scenes})
					for (auto &[name, path] : *bindings) {
						(void)name;

						if (!path.empty()) {
							addTarget(path);
						}
					}
			if (!object.triggerActions)
				continue;
			for (auto &action : object.triggerActions->actions) {
				if (action.operation != TriggerAction::Operation::LOAD_SCENE ||
				    action.scenePath.empty())
					continue;
				addTarget(action.scenePath);
			}
		}

		for (const auto &[resolvedPath, referringId] : targets) {
			const auto &path = *resolvedPath;
			const auto cached = loadedTargets.find(path);
			if (cached != loadedTargets.end()) {
				entries[cached->second].references.push_back({i, referringId});
				continue;
			}

			const auto existing = std::ranges::find_if(entries, [&](const auto &entry) {
				    return !entry.source.empty() &&
				           PathUtils::IsSameFile(entry.source, path);
			    });
			if (existing != entries.end()) {
				existing->references.push_back({i, referringId});
				loadedTargets.emplace(path, static_cast<std::size_t>(existing - entries.begin()));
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
					if (!loadPrefab)
						throw std::runtime_error(
						    "A Prefab dependency reader is required.");
					loadPrefab(path, target, counter);
				} else {
					load(path, target);
				}
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &error) {
				report(referringId, path, error);
				continue;
			}
			loadedTargets.emplace(path, entries.size());
			entries.push_back({path, std::move(target).TakeObjects(), prefab, counter,
			                   target.GetLighting(), target.UsesLegacyDirectionalLight(),
			                   target.GetFog(), {{i, referringId}}});
		}
	}

	return entries;
}
