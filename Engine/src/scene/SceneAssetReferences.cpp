#include "scene/SceneAssetReferences.h"
#include "scene/Scene.h"
#include <stdexcept>
#include <utility>

namespace {
using SceneAssetReferences::Kind;

auto SkipUnassignedPaths(auto apply) {
	return [apply = std::move(apply)](auto &path, Kind kind) {
		if (!path.empty()) {
			apply(path, kind);
		}
	};
}

template <class Object, class Apply>
void ForEachTriggerDestination(Object &object, const Apply &apply) {
	if (object.triggerActions)
		for (auto &action : object.triggerActions->actions)
			if (action.operation == TriggerAction::Operation::LOAD_SCENE)
				apply(action.scenePath, Kind::SCENE);
}

template <class Script, class Apply>
void ForEachScriptDependency(Script &script, const Apply &apply) {
	for (auto &[name, path] : script.prefabs) {
		(void)name;
		apply(path, Kind::PREFAB);
	}
	for (auto &[name, path] : script.scenes) {
		(void)name;
		apply(path, Kind::SCENE);
	}
}

template <class Object, class Apply>
void ForEach(Object &object, const Apply &apply) {
	ForEachTriggerDestination(object, apply);
	if (object.script) {
		apply(object.script->asset, Kind::ASSET);
		ForEachScriptDependency(*object.script, apply);
	}
	if (object.animationClip && object.animationClip->usesAsset)
		apply(object.animationClip->asset, Kind::ASSET);

	if (object.particleEmitter)
		apply(object.particleEmitter->texture, Kind::ASSET);
	if (object.image)
		apply(object.image->texture, Kind::ASSET);
	if (object.text)
		apply(object.text->fontAsset, Kind::ASSET);
	if (object.mesh)
		apply(object.mesh->modelPath, Kind::MODEL);
	if (object.meshRenderer) {
		for (auto &[slot, path] : object.meshRenderer->materials.slots) {
			(void)slot;
			apply(path, Kind::ASSET);
		}
		for (auto &[slot, path] : object.meshRenderer->textures.slots) {
			(void)slot;
			apply(path, Kind::ASSET);
		}
	}
	if (object.audioSource)
		apply(object.audioSource->clipPath, Kind::ASSET);
}

auto RewriteAssignedPaths(const auto &rewrite) {
	return SkipUnassignedPaths([&rewrite](auto &path, Kind) {
		path = rewrite(path);
	});
}
} // namespace

void SceneAssetReferences::Visit(
    const SceneObject &object,
    const std::function<void(const std::filesystem::path &)> &visit) {
	Visit(object, [&](const auto &path, Kind) { visit(path); });
}

void SceneAssetReferences::Visit(
    const SceneObject &object,
    const std::function<void(const std::filesystem::path &, Kind)> &visit) {
	ForEach(object, SkipUnassignedPaths(std::cref(visit)));
}

void SceneAssetReferences::Rewrite(
    SceneObject &object,
    const std::function<std::filesystem::path(const std::filesystem::path &)>
        &rewrite) {
	if (!rewrite)
		throw std::invalid_argument("An asset reference resolver is required.");
	ForEach(object, RewriteAssignedPaths(rewrite));
}

void SceneAssetReferences::RewriteSceneDependencies(
    SceneObject &object,
    const std::function<std::filesystem::path(const std::filesystem::path &)>
        &rewrite) {
	if (!rewrite)
		throw std::invalid_argument("An asset reference resolver is required.");
	const auto apply = RewriteAssignedPaths(rewrite);
	if (object.script)
		ForEachScriptDependency(*object.script, apply);
	ForEachTriggerDestination(object, apply);
}

void SceneAssetReferences::Rewrite(
    Scene &scene,
    const std::function<std::filesystem::path(const std::filesystem::path &)>
        &rewrite) {
	if (!rewrite)
		throw std::invalid_argument("An asset reference resolver is required.");
	const auto apply = RewriteAssignedPaths(rewrite);
	for (const auto &[id, value] : scene.GetObjects()) {
		(void)value;
		ForEach(*scene.FindObject(id), apply);
	}
}
