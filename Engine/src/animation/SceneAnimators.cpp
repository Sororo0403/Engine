#include "animation/SceneAnimators.h"
#include "graphics/model/ModelLoader.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <stdexcept>
#include <utility>

bool SceneAnimators::PathLess::operator()(
    const std::filesystem::path &a, const std::filesystem::path &b) const {
	return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) ==
	       CSTR_LESS_THAN;
}

bool SceneAnimators::Apply(State &state, std::string &error) {
	if (!state.applied) {
		state.pose.reset();
		return true;
	}

	if (state.fadeSource && state.fadeElapsed == 0) {
		state.pose = state.fadeSource;
		return true;
	}

	const float weight =
	    state.fadeSource
	        ? static_cast<float>(state.fadeElapsed / state.fadeDuration)
	        : 1.0f;
	auto pose = std::make_shared<ModelAnimationPose>();
	if (!state.resource->sampler.Sample(state.clip, state.cursor, false, *pose,
	                                    error, state.fadeSource.get(), weight))
		return false;
	state.pose = std::move(pose);
	return true;
}

std::shared_ptr<const SceneAnimators::Resource>
SceneAnimators::LoadResource(const std::filesystem::path &path, const LoadModel &load,
                             std::string &error) {
	auto resource = std::make_shared<Resource>();
	if (load)
		resource->data = load(path, error);
	else {
		ModelData model;
		if (ModelLoader::Load(path, model))
			resource->data = std::move(model.animation);
	}

	if (!resource->data || resource->data->clips.empty())
		throw std::runtime_error(
		    error.empty()
		        ? "Animator needs a model containing an animation clip."
		        : error);
	if (!resource->sampler.Initialize(resource->data, error))
		throw std::runtime_error(error);
	for (const auto &part : resource->data->meshes)
		resource->vertices += part.mesh.vertices.size();
	for (const auto &clip : resource->data->clips)
		for (const auto &track : clip.tracks)
			resource->keys += track.positions.size() +
			                  track.rotations.size() +
			                  track.scales.size();
	return resource;
}

std::pair<std::filesystem::path, std::shared_ptr<const SceneAnimators::Resource>>
SceneAnimators::PrepareModel(const SceneObject &object, ModelCache &models,
                             ModelPreparation &preparation, std::string &error) {
	if (!object.HasMesh())
		throw std::runtime_error(
		    "Animator requires a Mesh with a model.");
	const auto path =
	    PathUtils::ResolveFromExecutable(object.mesh->modelPath)
	        .lexically_normal();
	if (auto at = models.find(path); at != models.end())
		return std::pair{path, at->second};
	if (!preparation.allowLoad)
		throw std::runtime_error(
		    "Animator model must be prepared before the callback.");
	if (models.size() >= kMaximumModels)
		throw std::runtime_error(
		    "Animator model cache exceeds 128 assets.");
	const auto resource = LoadResource(path, preparation.load, error);
	if (resource->vertices > kMaximumVertices - preparation.vertices ||
	    resource->keys > kMaximumKeys - preparation.keys)
		throw std::runtime_error(
		    "Animator model cache exceeds four million vertices or two "
		    "million keys.");
	preparation.vertices += resource->vertices;
	preparation.keys += resource->keys;
	models.emplace(path, resource);
	return {path, resource};
}

std::size_t SceneAnimators::FindInitialClip(const Resource &resource, std::string_view name) {
	if (name.empty())
		return std::size_t{0};
	const auto &clips = resource.data->clips;
	for (std::size_t i = 0; i < clips.size(); ++i)
		if (clips[i].name == name)
			return i;
	throw std::runtime_error(
	    std::format("Animator clip was not found: {}", name));
}

SceneAnimators::State SceneAnimators::MakeInitialState(
    SceneObjectId id, const AnimatorComponent &settings, const std::filesystem::path &path,
    const std::shared_ptr<const Resource> &resource, std::size_t initialClip, bool preserve) const {
	State state;
	const auto old = states_.find(id);
	if (preserve && old != states_.end() &&
	    old->second.settings == settings &&
	    !PathLess{}(old->second.path, path) &&
	    !PathLess{}(path, old->second.path))
		state = old->second;
	else {
		state.settings = settings;
		state.path = path;
		state.resource = resource;
		state.clip = initialClip;
		state.speed = settings.speed;
		state.loop = settings.loop;
		state.playing = state.pendingStart = settings.playOnStart;
	}
	return state;
}

void SceneAnimators::PreparePrefabModels(
    std::span<const std::shared_ptr<const Scene>> prefabs, ModelCache &models,
    ModelPreparation &preparation, std::string &error) {
	for (const auto &prefab : prefabs) {
		if (!prefab)
			throw std::runtime_error("Animator Prefab data is missing.");
		for (const auto &[id, object] : prefab->GetObjects()) {
			(void)id;
			if (!object.animator)
				continue;
			if (!object.animator->IsValid())
				throw std::runtime_error(
				    "Prefab Animator settings are invalid.");
			const auto [path, resource] = PrepareModel(object, models, preparation, error);
			(void)path;
			(void)FindInitialClip(*resource, object.animator->clip);
		}
	}
}

bool SceneAnimators::Configure(
    const Scene &scene, bool preserve, std::string &error,
    SceneObjectId *invalidObject, const LoadModel &load,
    std::span<const std::shared_ptr<const Scene>> prefabs, bool allowLoad) {
	error.clear();
	SceneObjectId current = 0;

	try {
		auto models = preserve ? models_ : decltype(models_){};
		std::map<SceneObjectId, State> next;
		std::size_t totalVertices = 0, totalKeys = 0;

		for (const auto &[path, resource] : models) {
			(void)path;
			totalVertices += resource->vertices;
			totalKeys += resource->keys;
		}

		ModelPreparation preparation{load, allowLoad, totalVertices, totalKeys};

		SceneActivity::States active;
		if (!SceneActivity::BuildStates(scene, active))
			throw std::runtime_error("Animator hierarchy is invalid.");
		for (const auto &[id, object] : scene.GetObjects()) {
			if (!object.animator)
				continue;
			current = id;
			const auto &settings = *object.animator;
			if (!settings.IsValid())
				throw std::runtime_error("Animator settings are invalid.");
			const auto [path, resource] =
			    PrepareModel(object, models, preparation, error);
			const auto initialClip = FindInitialClip(*resource, settings.clip);
			auto state = MakeInitialState(id, settings, path, resource, initialClip, preserve);

			if (state.pendingStart && active.at(id)) {
				state.pendingStart = false;
				state.applied = true;
				if (!Apply(state, error))
					throw std::runtime_error(error);
			}

			next.emplace(id, std::move(state));
		}

		current = 0;

		PreparePrefabModels(prefabs, models, preparation, error);

		models_ = std::move(models);
		states_ = std::move(next);
		error.clear();
		if (invalidObject)
			*invalidObject = 0;
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		if (invalidObject)
			*invalidObject = current;
		return false;
	}
}

void SceneAnimators::AdvancePlayback(State &state, double step) {
	state.pendingStart = false;
	state.applied = true;
	const double duration =
	    state.resource->data->clips[state.clip].duration;

	if (state.fadeSource) {
		state.fadeElapsed += step;
		if (state.fadeElapsed >= state.fadeDuration)
			state.fadeSource.reset();
	}

	state.cursor += step * state.speed;
	if (state.loop)
		state.cursor = std::fmod(state.cursor, duration);
	else if (state.cursor >= duration) {
		state.cursor = duration;
		state.playing = bool(state.fadeSource);
	}
}

bool SceneAnimators::Advance(const Scene &scene, float seconds,
                             std::string &error) {
	try {
		if (!std::isfinite(seconds) || seconds < 0)
			throw std::runtime_error("Animator time is invalid.");
		if (seconds == 0) {
			error.clear();
			return true;
		}

		SceneActivity::States active;
		if (!SceneActivity::BuildStates(scene, active))
			throw std::runtime_error("Animator hierarchy is invalid.");
		for (auto &[id, state] : states_) {
			const auto *object = scene.FindObject(id);
			if (!object || !object->animator)
				throw std::runtime_error("Animator object is missing.");
			if (!active.at(id) || !state.playing)
				continue;
			AdvancePlayback(state, (std::min)(seconds, .1f));

			if (!Apply(state, error))
				throw std::runtime_error(error);
		}

		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

namespace {
std::size_t ResolvePlaybackClip(const Scene &scene, SceneObjectId id,
                                const ModelAnimationData &data, std::size_t currentClip,
                                bool fade, std::string_view clip, double number) {
	const auto &clips = data.clips;
	if (fade && (!std::isfinite(number) || number < 0 || number > 10 ||
	             clip.empty()))
		throw std::runtime_error(
		    "Animator cross-fade requires a clip name and a duration "
		    "from 0 to 10 seconds.");
	if (!SceneActivity::IsActive(scene, id))
		throw std::runtime_error(
		    "Activate the object before playing its Animator.");
	if (!AnimatorComponent::IsValidClip(clip))
		throw std::runtime_error("Animator clip name is invalid.");
	std::size_t index = currentClip;

	if (!clip.empty()) {
		index = 0;
		while (index < clips.size() && clips[index].name != clip)
			++index;
		if (index == clips.size())
			throw std::runtime_error("Animator clip was not found.");
	}
	return index;
}

float ValidateSpeed(double number) {
	if (!std::isfinite(number) || number <= 0 ||
	    number > AnimatorComponent::kMaximumSpeed)
		throw std::runtime_error(
		    "Animator speed must be greater than zero and at most 16.");
	const float speed = static_cast<float>(number);
	if (!std::isfinite(speed) || speed <= 0)
		throw std::runtime_error(
		    "Animator speed is too small to represent.");
	return speed;
}
} // namespace

bool SceneAnimators::StartPlayback(const Scene &scene, SceneObjectId id, State &state,
                                   bool fade, std::string_view clip, double number,
                                   bool flag, std::string &error) {
	const auto index =
	    ResolvePlaybackClip(scene, id, *state.resource->data, state.clip, fade, clip, number);
	const bool clipChanged = index != state.clip;
	const bool restart = fade ? number == 0 : flag;
	if (fade && number > 0 && (clipChanged || !state.applied)) {
		state.fadeSource = state.pose;

		if (!state.fadeSource) {
			auto bind = std::make_shared<ModelAnimationPose>();
			if (!state.resource->sampler.Sample(std::nullopt, 0, false,
			                                    *bind, error))
				return false;
			state.fadeSource = std::move(bind);
		}

		state.fadeElapsed = 0;
		state.fadeDuration = number;
	} else if (restart || (!fade && clipChanged)) {
		state.fadeSource.reset();
	}
	if (restart || clipChanged)
		state.cursor = 0;
	state.clip = index;
	state.playing = state.applied = true;
	return true;
}

void SceneAnimators::SeekPlayback(State &state, double number) {
	const double duration =
	    state.resource->data->clips[state.clip].duration;
	if (!std::isfinite(number) || number < 0 || number > duration)
		throw std::runtime_error(
		    "Animator seek must be inside the clip duration.");
	state.fadeSource.reset();
	state.cursor = number;
	state.applied = true;
	if (!state.loop && number == duration)
		state.playing = false;
}

bool SceneAnimators::ApplyOperation(const Scene &scene, SceneObjectId id,
                                    State &state, Operation operation,
                                    std::string_view clip, double number,
                                    bool flag, std::string &error) {
	if (operation != Operation::SPEED && operation != Operation::LOOP)
		state.pendingStart = false;
	switch (operation) {
	case Operation::PLAY:
	case Operation::CROSS_FADE:
		if (!StartPlayback(scene, id, state, operation == Operation::CROSS_FADE,
		                   clip, number, flag, error))
			return false;
		break;
	case Operation::PAUSE:
		state.playing = false;
		break;
	case Operation::STOP:
		state.cursor = 0;
		state.fadeSource.reset();
		state.playing = state.applied = false;
		break;
	case Operation::SEEK:
		SeekPlayback(state, number);
		break;
	case Operation::SPEED:
		state.speed = ValidateSpeed(number);
		break;
	case Operation::LOOP:
		state.loop = flag;
		break;
	default:
		throw std::runtime_error("Animator operation is invalid.");
	}
	return true;
}

bool SceneAnimators::Control(const Scene &scene, SceneObjectId id,
                             Operation operation, std::string_view clip,
                             double number, bool flag, std::string &error) {
	try {
		auto found = states_.find(id);
		const auto *object = scene.FindObject(id);
		if (found == states_.end() || !object || !object->animator)
			throw std::runtime_error(
			    "This object requires a prepared Animator.");
		auto state = found->second;
		if (!ApplyOperation(scene, id, state, operation, clip, number, flag, error))
			return false;
		if (!Apply(state, error))
			return false;
		found->second = std::move(state);
		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

std::optional<AnimatorPlaybackState>
SceneAnimators::GetState(SceneObjectId id) const {
	const auto at = states_.find(id);
	if (at == states_.end())
		return std::nullopt;
	const auto &s = at->second;
	const auto &clip = s.resource->data->clips[s.clip];
	return AnimatorPlaybackState{clip.name, s.cursor,  clip.duration, s.speed,
	                             s.loop,    s.playing, s.applied};
}

bool SceneAnimators::Snapshot(const Scene &scene,
                              std::vector<AnimatorDrawPose> &poses,
                              std::string &error) const {
	try {
		SceneActivity::States active;
		if (!SceneActivity::BuildStates(scene, active))
			throw std::runtime_error("Animator hierarchy is invalid.");
		std::vector<AnimatorDrawPose> next;

		for (const auto &[id, state] : states_) {
			const auto activity = active.find(id);
			if (activity == active.end())
				throw std::runtime_error("Animator object is missing.");
			if (activity->second && state.applied && state.pose)
				next.push_back({id, state.resource->data, state.pose});
		}

		poses = std::move(next);
		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}
