#include "assets/SceneAssetValidation.h"
#include "animation/AnimationClipAsset.h"
#include "animation/SceneAnimators.h"
#include "scripting/LuaScript.h"
#include <algorithm>
#include <array>

#include "assets/AssetDependencies.h"
#include "assets/ImageValidation.h"
#include "audio/WaveReader.h"
#include "gameplay/SceneSimulation.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/TextRasterizer.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include <format>
#include <iterator>
#include <map>
#include <new>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
struct AssetError {
	std::string message;
	std::filesystem::path path;
	SceneObjectId destinationObjectId = 0;
};

template <class Cache, class Collect>
const std::vector<AssetError> &InspectDependency(const std::filesystem::path &path,
                                                Cache &cache, const Collect &collect) {
	auto [entry, inserted] = cache.try_emplace(path);

	if (!inserted) {
		return entry->second;
	}

	auto &errors = entry->second;
	std::filesystem::path source;

	try {
		source = PathUtils::ResolveFromExecutable(path);
		const auto files = collect(path);
		std::set<std::filesystem::path> seen;

		for (const auto &file : files) {
			if (!seen.insert(file.lexically_normal()).second) {
				continue;
			}

			if (!std::filesystem::is_regular_file(file)) {
				errors.push_back({"Missing asset file: " +
				                  PathUtils::ToUtf8(file), file});
			}
		}
	} catch (const AssetDependencies::MissingModelDependencies &error) {
		std::ranges::transform(error.paths, std::back_inserter(errors), [](const auto &file) {
			return AssetError{AssetDependencies::DescribeMissingModelDependency(file), file};
		});
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const std::exception &error) {
		errors.push_back(
		    {std::format("{}: {}", PathUtils::ToUtf8(path), error.what()),
		     std::move(source)});
	}

	return errors;
}

std::array<std::filesystem::path, 1> CollectUITexture(const std::filesystem::path &image) {
	const auto file = AssetDependencies::ResolveTexture(image);
	if (std::filesystem::is_regular_file(file))
		ImageValidation::Read(file, 4096);
	return {file};
}

struct Inspection {
	std::vector<SceneValidationIssue> issues;
	std::map<std::filesystem::path, std::vector<AssetError>> models, textures, materials,
	    monoAudio, stereoAudio, scenes, scripts, uiTextures, prefabs, clips, fonts;
	std::map<std::pair<std::filesystem::path, std::string>,
	         std::vector<AssetError>>
	    arrivals;

	void Add(SceneObjectId id, const SceneObject &object, std::string_view field,
	         std::span<const AssetError> errors, const std::filesystem::path &model = {});
	void InspectSceneActions(SceneObjectId id, const SceneObject &object);
	void InspectUIAssets(SceneObjectId id, const SceneObject &object);
	void InspectScriptAssets(SceneObjectId id, const SceneObject &object);
	void InspectAnimationClip(SceneObjectId id, const SceneObject &object);
	void InspectAudio(SceneObjectId id, const SceneObject &object);
	void InspectMeshAssets(SceneObjectId id, const SceneObject &object);
	void InspectAnimators(const Scene &scene);
};

void Inspection::Add(SceneObjectId id, const SceneObject &object, std::string_view field,
                     std::span<const AssetError> errors, const std::filesystem::path &model) {
	std::ranges::transform(errors, std::back_inserter(issues), [&](const AssetError &error) {
		return SceneValidationIssue{
		    id,
		    std::format("{}: {} Object: \"{}\" (ID {}).", field, error.message,
		                object.name.empty() ? "Object" : object.name, id),
		    error.path, error.destinationObjectId, model};
	});
}

void Inspection::InspectSceneActions(SceneObjectId id, const SceneObject &object) {
	if (object.triggerActions)
		for (const auto &action : object.triggerActions->actions) {
			if (action.operation != TriggerAction::Operation::LOAD_SCENE ||
			    action.scenePath.empty())
				continue;
			if (!action.arrivalTag.empty()) {
				auto [entry, inserted] = arrivals.try_emplace(
				    {action.scenePath, action.arrivalTag});
				if (inserted) {
					Scene target;
					std::string error;
					SceneObjectId invalidObject = 0;
					if (!SceneSerializer::Load(target, action.scenePath))
						error = "Could not read destination scene: " +
						        PathUtils::ToUtf8(action.scenePath);
					else
						SceneSimulation::ValidateArrival(
						    std::move(target), action.arrivalTag, error, {}, invalidObject);
					if (!error.empty()) {
						const auto &path = action.scenePath;
						const auto location =
						    path.is_absolute() || !path.has_root_path()
						        ? PathUtils::ResolveFromExecutable(path)
						        : std::filesystem::path{};
						entry->second.push_back(
						    {std::move(error), location,
						     target.Contains(invalidObject) ? invalidObject : 0});
					}
				}

				Add(id, object, "Load Scene", entry->second);
				continue;
			}

			Add(id, object, "Load Scene",
			    InspectDependency(action.scenePath, scenes, [](const auto &path) {
				    Scene target;
				    if (!SceneSerializer::Load(target, path))
					    throw std::runtime_error(
					        "Could not read destination scene.");
				    return std::vector<std::filesystem::path>{
				        PathUtils::ResolveFromExecutable(path)};
			    }));
		}
}

void Inspection::InspectUIAssets(SceneObjectId id, const SceneObject &object) {
	if (object.text && !object.text->fontAsset.empty())
		Add(id, object, "UI Text Font", InspectDependency(object.text->fontAsset, fonts, [](const auto &path) {
			const auto file = PathUtils::ResolveFromExecutable(path);
			if (std::filesystem::is_regular_file(file))
				TextRasterizer::ValidateFontAsset(file);
			return std::array{file};
		}));
	if (object.image && !object.image->texture.empty())
		Add(id, object, "UI Image",
		    InspectDependency(object.image->texture, uiTextures, CollectUITexture));
	if (object.particleEmitter && !object.particleEmitter->texture.empty())
		Add(id, object, "Particle Image",
		    InspectDependency(object.particleEmitter->texture, uiTextures, CollectUITexture));
}

void Inspection::InspectScriptAssets(SceneObjectId id, const SceneObject &object) {
	if (object.script) {
		for (const auto &[name, path] : object.script->scenes) {
			if (path.empty())
				continue;
			Add(id, object, "Script Scene " + name,
			    InspectDependency(path, scenes, [](const auto &file) {
				    Scene loaded;
				    if (!SceneSerializer::Load(loaded, file))
					    throw std::runtime_error(
					        "Could not read Script Scene.");
				    return std::vector<std::filesystem::path>{
				        PathUtils::ResolveFromExecutable(file)};
			    }));
		}
		for (const auto &[name, path] : object.script->prefabs) {
			if (path.empty())
				continue;
			Add(id, object, "Script Prefab " + name,
			    InspectDependency(path, prefabs, [](const auto &file) {
				    Scene loaded;
				    std::string error;
				    if (!PrefabSerializer::Load(file, loaded, error))
					    throw std::runtime_error(error);
				    return std::vector<std::filesystem::path>{
				        PathUtils::ResolveFromExecutable(file)};
			    }));
		}
	}
	if (object.script && !object.script->asset.empty()) {
		Add(id, object, "Lua Script",
		    InspectDependency(object.script->asset, scripts, [](const auto &path) {
			    auto absolute = PathUtils::ResolveFromExecutable(path);
			    absolute.make_preferred();
			    std::string source, error;
			    LuaScriptProgram program;
			    if (!LuaScript::Read(absolute, source, error) ||
			        !LuaScript::Compile(source, PathUtils::ToUtf8(absolute),
			                            program, error))
				    throw std::runtime_error(error);
			    return std::vector<std::filesystem::path>{std::move(absolute)};
		    }));
	}
}

void Inspection::InspectAnimationClip(SceneObjectId id, const SceneObject &object) {
	if (object.animationClip && object.animationClip->usesAsset) {
		const auto &asset = object.animationClip->asset;
		if (asset.empty()) {
			const std::array missing{AssetError{"Assign an Animation Clip.", {}}};
			Add(id, object, "Animation Clip", missing);
		} else {
			Add(id, object, "Animation Clip",
			    InspectDependency(asset, clips, [](const auto &path) {
				    AnimationClipComponent clip;
				    std::string error;
				    if (!AnimationClipAsset::Load(path, clip, error))
					    throw std::runtime_error(error);
				    return std::vector<std::filesystem::path>{
				        PathUtils::ResolveFromExecutable(path)};
			    }));
		}
	}
}

void Inspection::InspectAudio(SceneObjectId id, const SceneObject &object) {
	if (object.audioSource && !object.audioSource->clipPath.empty()) {
		const bool spatial = object.audioSource->spatial;
		Add(id, object, "Audio Source",
		    InspectDependency(object.audioSource->clipPath,
		            spatial ? monoAudio : stereoAudio,
		            [spatial](const auto &path) {
			            const auto file = AssetDependencies::ResolveAudio(path);
			            if (std::filesystem::is_regular_file(file)) {
				            WaveData wave;
				            std::string error;
				            if (!WaveReader::Load(file, wave, error))
					            throw std::runtime_error(error);
				            if (spatial && wave.channels != 1)
					            throw std::runtime_error("Spatial Audio Source needs a mono WAV clip.");
			            }
			            return std::array{file};
		            }));
	}
}

void Inspection::InspectMeshAssets(SceneObjectId id, const SceneObject &object) {
	if (object.HasMesh()) {
		Add(id, object, "Mesh", InspectDependency(object.mesh->modelPath, models,
		                    [](const auto &path) {
			                    return AssetDependencies::ModelFiles(path);
		                    }), object.mesh->modelPath);
	}

	if (object.meshRenderer) {
		for (const auto &[slot, path] : object.meshRenderer->materials.slots) {
			Add(id, object, std::format("Material Asset slot {}", slot),
			    InspectDependency(path, materials, [](const auto &material) {
				    const auto files = AssetDependencies::MaterialFiles(material);
				    if (files.size() > 1 && std::filesystem::is_regular_file(files[1]))
					    ImageValidation::Read(files[1]);
				    return files;
			    }), path);
		}
		for (const auto &[slot, path] :
		     object.meshRenderer->textures.slots) {
			Add(id, object, std::format("Mesh Renderer slot {}", slot),
			    InspectDependency(path, textures, [](const auto &image) {
				    const auto file = AssetDependencies::ResolveTexture(image);
				    if (std::filesystem::is_regular_file(file))
					    ImageValidation::Read(file);
				    return std::array{file};
			    }));
		}
	}
}

void Inspection::InspectAnimators(const Scene &scene) {
	if (std::any_of(scene.GetObjects().begin(), scene.GetObjects().end(),
	                [](const auto &entry) {
		                return entry.second.animator.has_value();
	                })) {
		SceneAnimators validation;
		std::string issue;
		SceneObjectId object = 0;
		if (!validation.Configure(scene, false, issue, &object))
			issues.push_back({object, "Animator: " + issue});
	}
}
} // namespace

std::vector<SceneValidationIssue> SceneAssetValidation::Inspect(const Scene &scene) {
	Inspection inspection;
	for (const auto &[id, object] : scene.GetObjects()) {
		inspection.InspectSceneActions(id, object);
		inspection.InspectUIAssets(id, object);
		inspection.InspectScriptAssets(id, object);
		inspection.InspectAnimationClip(id, object);
		inspection.InspectAudio(id, object);
		inspection.InspectMeshAssets(id, object);
	}
	inspection.InspectAnimators(scene);
	return std::move(inspection.issues);
}
