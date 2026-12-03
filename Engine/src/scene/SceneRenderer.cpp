#include "scene/SceneRenderer.h"
#include "audio/AudioClipManager.h"
#include "graphics/render/ParticleRenderer.h"
#include "ui/CanvasLayout.h"
#include <stdexcept>

#include "core/Logger.h"
#include "gameplay/SceneSimulation.h"
#include "platform/windows/PathUtils.h"
#include "graphics/model/ModelManager.h"
#include "graphics/render/RenderSystem.h"
#include "graphics/render/RenderTexture.h"
#include "graphics/render/RenderWorld.h"
#include "graphics/ui/CanvasRenderer.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneLighting.h"

#include <algorithm>
#include <exception>
#include <format>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace {
bool SynchronizeLighting(const Scene &scene, const SceneHierarchy::WorldTransforms &transforms,
                         const SceneActivity::States &active, float fallbackAmbient,
                         RenderWorld &world) {
	std::string lightError;
	SceneObjectId invalidObject = 0;
	const auto reportFailure = [&](const char *fallback) {
		if (invalidObject != 0) {
			Logger::Error(std::format("SceneRenderer: 物体{}: {}", invalidObject, lightError));
		} else {
			Logger::Error(lightError.empty() ? fallback : lightError);
		}
		return false;
	};
	DirectionalLightsData directionalLights;
	ShadowSettings shadows;

	if (!SceneLighting::CollectDirectionalLights(scene, transforms, active,
	                                             fallbackAmbient, directionalLights,
	                                             shadows, lightError, &invalidObject) ||
	    !world.SetShadows(shadows)) {
		return reportFailure("Directional Light update failed.");
	}
	world.SetDirectionalLights(directionalLights);

	std::vector<PointLightData> lights;

	if (!SceneLighting::CollectPointLights(scene, transforms, active,
	                                      lights, lightError, &invalidObject) ||
	    !world.SetPointLights(lights)) {
		return reportFailure("Point Light update failed.");
	}

	std::vector<SpotLightData> spotLights;

	if (!SceneLighting::CollectSpotLights(scene, transforms, active,
	                                     spotLights, lightError, &invalidObject) ||
	    !world.SetSpotLights(spotLights)) {
		return reportFailure("Spot Light update failed.");
	}
	return true;
}

void AppendParticleImage(const SceneObject &object,
                         std::vector<std::filesystem::path> &images) {
	if (object.particleEmitter && !object.particleEmitter->texture.empty()) {
		images.push_back(object.particleEmitter->texture);
	}
}

std::string MaterialLoadError(const std::filesystem::path &path, std::string_view reason) {
	return std::format("Could not load material {}: {}", PathUtils::ToUtf8(path), reason);
}

void PreparePrefabMaterials(const MeshRendererComponent &renderer,
                            RenderSystem &render, std::string &error) {
	for (const auto &slot : renderer.materials.slots) {
		const auto &path = slot.second;
		MaterialAsset asset;
		if (!MaterialSerializer::Load(path, asset, error))
			throw std::runtime_error(MaterialLoadError(path, error));
		const auto texture = asset.GetBaseColorTexturePath(path);
		if (!texture.empty() && !render.GetMaterials().LoadTexture(texture))
			throw std::runtime_error(std::format("Could not prepare Prefab material texture: {}",
			                                     PathUtils::ToUtf8(texture)));
	}
	const auto &textures = renderer.textures.slots;
	const auto failed = std::ranges::find_if(textures, [&](const auto &slot) {
		return !render.GetMaterials().LoadTexture(slot.second);
	});
	if (failed != textures.end())
		throw std::runtime_error("Could not prepare Prefab material.");
}

void PreparePrefabAudio(const SceneObject &object, AudioClipManager &clips,
                        std::string &error) {
	if (!object.audioSource || object.audioSource->clipPath.empty())
		return;
	const auto clip = clips.Load(object.audioSource->clipPath, error);
	if (!clip)
		throw std::runtime_error(error);
	if (object.audioSource->spatial && clip.GetChannels() != 1)
		throw std::runtime_error("Spatial Prefab audio requires mono WAV.");
}

bool HasBackgroundCanvas(const Scene &scene) {
	return std::ranges::any_of(scene.GetObjects(), [](const auto &entry) {
		const auto &canvas = entry.second.canvas;
		return canvas && canvas->enabled && canvas->background;
	});
}
} // namespace

SceneRenderer::SceneRenderer(const Scene &scene, ModelManager &models,
                             RenderSystem &render, ModelLoadFailure failure)
    : scene_(scene), models_(models), render_(render),
      modelLoadFailure_(failure) {
}

SceneRenderer::~SceneRenderer() = default;

bool SceneRenderer::SetFallbackAmbient(float fallback) {
	if (!world_ || !(fallback >= 0.0f && fallback <= 1.0f))
		return false;

	fallbackAmbient_ = fallback;
	return true;
}

bool SceneRenderer::Initialize() {
	if (world_) {
		Logger::Error("SceneRenderer::Initialize: 初期化済みです。");
		return false;
	}

	world_ = render_.CreateWorld();

	if (!world_) {
		Logger::Error("SceneRenderer: 描画ワールドの作成に失敗しました。");
		return false;
	}

	canvas_ = render_.CreateCanvas(modelLoadFailure_ == ModelLoadFailure::SKIP);

	if (!canvas_) {
		world_.reset();
		return false;
	}

	particles_ = render_.CreateParticles();
	return bool(particles_);
}

bool SceneRenderer::PrepareSceneModels(std::string &error, SceneObjectId *invalidObject) {
	if (invalidObject) {
		*invalidObject = 0;
	}
	std::set<std::filesystem::path> prepared;
	for (const auto &[id, object] : scene_.GetObjects()) {
		if (!object.HasMesh() || !object.mesh->preload ||
		    !prepared.insert(object.mesh->modelPath).second)
			continue;
		if (!models_.Load(object.mesh->modelPath)) {
			if (invalidObject) {
				*invalidObject = id;
			}
			error = std::format("Could not preload the model for object \"{}\" "
			                    "(ID {}).", object.name, id);
			return false;
		}
	}
	error.clear();
	return true;
}

bool SceneRenderer::PreparePrefabResources(
    std::span<const std::shared_ptr<const Scene>> prefabs,
    AudioClipManager &clips, std::string &error) {
	try {
		if (!canvas_)
			throw std::runtime_error(
			    "Initialize the renderer before preparing Prefabs.");
		std::vector<std::filesystem::path> images, particleImages;

		for (auto it = prefabs.begin(); it != prefabs.end(); ++it) {
			const auto &scene = *it;
			if (!scene)
				throw std::runtime_error("Prefab scene is missing.");
			if (std::ranges::find(preparedPrefabs_, scene) != preparedPrefabs_.end() ||
			    std::find(prefabs.begin(), it, scene) != it)
				continue;
			for (const auto &[id, o] : scene->GetObjects()) {
				(void)id;
				if (o.HasMesh() && !models_.Load(o.mesh->modelPath))
					throw std::runtime_error("Could not prepare Prefab model.");
				if (o.meshRenderer)
					PreparePrefabMaterials(*o.meshRenderer, render_, error);
				PreparePrefabAudio(o, clips, error);

				AppendParticleImage(o, particleImages);
				if (o.image && !o.image->texture.empty())
					images.push_back(o.image->texture);
			}
		}

		if (!canvas_->PrepareImages(images, error) ||
		    !particles_->PrepareImages(particleImages, error))
			return false;
		preparedPrefabs_.assign(prefabs.begin(), prefabs.end());
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

void SceneRenderer::ClearPrefabResources() {
	preparedPrefabs_.clear();
	particleBatches_.clear();
	animatorPoses_.clear();
	if (particles_)
		particles_->Clear();
	if (canvas_)
		canvas_->ClearPreparedImages();
}

bool SceneRenderer::PrepareParticleImages(std::string &error) {
	std::vector<std::filesystem::path> images;
	for (const auto &entry : scene_.GetObjects()) {
		AppendParticleImage(entry.second, images);
	}
	for (const auto &batch : particleBatches_) {
		if (!batch.texture.empty()) {
			images.push_back(batch.texture);
		}
	}
	return particles_->PrepareImages(images, error);
}

bool SceneRenderer::Update(int width, int height) {
	if (!world_ || !particles_) {
		Logger::Error("SceneRenderer is not initialized.");
		return false;
	}

	try {
		std::string error;
		if (modelLoadFailure_ != ModelLoadFailure::SKIP && !PrepareParticleImages(error)) {
			Logger::Error(error);
			return false;
		}

		if (!SynchronizeObjects())
			return false;
		const bool updated = width == 0 && height == 0
		                         ? render_.Update(*world_)
		                         : render_.Update(*world_, width, height);
		if (!updated)
			return false;
		DirectX::XMFLOAT4X4 view, projection;

		if (!world_->GetCameraMatrices(view, projection)) {
			Logger::Error("Could not get camera matrices for scene particles.");
			return false;
		}
		if (!particles_->Update(particleBatches_, view, projection, error)) {
			Logger::Error(error);
			return false;
		}

		drawCanvas_ = screenUIEnabled_ || HasBackgroundCanvas(scene_);
		if (drawCanvas_ && !render_.UpdateCanvas(*canvas_, scene_, width, height,
		                                         buttonVisuals_, screenUIEnabled_))
			return false;
		return true;
	} catch (const std::exception &error) {
		Logger::Error(std::format("SceneRenderer update: {}", error.what()));
		return false;
	}
}

void SceneRenderer::Draw(RenderTexture *target) const {
	if (!world_) {
		Logger::Error("SceneRenderer::Draw: 未初期化です。");
		return;
	}

	auto *canvas = drawCanvas_ ? canvas_.get() : nullptr;
	if (!target) {
		render_.Draw(*world_, canvas, particles_.get());
		return;
	}

	const float clearColor[4] = {0.1f, 0.1f, 0.1f, 1.0f};
	render_.Draw(*world_, *target, clearColor, canvas, particles_.get());
}

const MaterialAsset *SceneRenderer::LoadSharedMaterialFile(const std::filesystem::path &file) {
	std::error_code error;
	const auto modified = std::filesystem::last_write_time(file, error);
	if (error) {
		materialFiles_.erase(file);
		return nullptr;
	}
	const auto size = std::filesystem::file_size(file, error);
	if (error)
		return nullptr;
	auto [cached, fresh] = materialFiles_.try_emplace(file);
	auto &record = cached->second;
	if (fresh || record.modified != modified || record.size != size) {
		MaterialFile next{.modified = modified, .size = size};
		MaterialAsset asset;
		std::string problem;
		if (MaterialSerializer::Load(file, asset, problem)) {
			next.asset = std::move(asset);
		} else {
			Logger::Error(MaterialLoadError(file, problem));
		}
		record = std::move(next);
	}
	return record.asset ? &*record.asset : nullptr;
}

bool SceneRenderer::ApplyAnimationPose(SceneObjectId id, const SceneObject &object,
                                       const Object &renderObject) {
	const auto animator = animatorPoses_.find(id);
	const ModelAnimationPose *skin = nullptr;

	if (object.animator && animator != animatorPoses_.end()) {
		if (animator->second.model !=
		    models_.GetAnimationData(renderObject.model)) {
			Logger::Error("Animator model changed while playing. Restart "
			              "Play to reload its clips.");
			return false;
		}

		skin = animator->second.pose.get();
	}

	return world_->SetAnimationPose(renderObject.handle, skin);
}

struct SceneRenderer::FrameAssets {
	explicit FrameAssets(SceneRenderer &owner) : renderer(owner) {}
	SceneRenderer &renderer;

	// 同じ更新内のモデル参照を共有し、ファイルパスの解決を繰り返さない。
	std::map<std::filesystem::path, ModelHandle> loadedModels;
	ModelHandle LoadModel(const std::filesystem::path &path) {
		if (const auto found = loadedModels.find(path); found != loadedModels.end()) {
			return found->second;
		}
		auto model = renderer.models_.Load(path);
		if (model) {
			loadedModels.emplace(path, model);
		}
		return model;
	}

	// ファイルの更新確認は描画更新ごとに同じ画像につき一度だけ行う。
	std::map<std::filesystem::path, MaterialHandle> materials;
	MaterialHandle LoadMaterial(const std::filesystem::path &path) {
		auto [entry, inserted] = materials.try_emplace(path);
		if (inserted)
			entry->second = renderer.render_.GetMaterials().LoadTexture(path);
		return entry->second;
	}

	std::map<std::filesystem::path, const MaterialAsset *> sharedMaterials;
	const MaterialAsset *LoadShared(const std::filesystem::path &path) {
		const auto file = PathUtils::ResolveFromExecutable(path).lexically_normal();
		auto [entry, inserted] = sharedMaterials.try_emplace(file, nullptr);
		if (!inserted)
			return entry->second;
		entry->second = renderer.LoadSharedMaterialFile(file);
		return entry->second;
	}
};

bool SceneRenderer::ApplyMaterials(const MeshRendererComponent &meshRenderer,
                                   const Object &renderObject, FrameAssets &cache) {
	const auto materialCount = models_.GetMaterialCount(renderObject.model);
	for (std::size_t slot = 0; slot < materialCount; ++slot) {
		const auto *overridePath = meshRenderer.textures.FindPath(slot);
		const auto *materialPath = meshRenderer.materials.FindPath(slot);
		const auto *shared = materialPath ? cache.LoadShared(*materialPath) : nullptr;
		MaterialHandle material;
		if (overridePath) {
			material = cache.LoadMaterial(*overridePath);
		} else if (shared) {
			const auto texture = shared->GetBaseColorTexturePath(*materialPath).lexically_normal();
			material = cache.LoadMaterial(texture);
		}

		// 上書きがない場合は、モデルの既定の材質へ戻す。
		auto *slotData = world_->SetMaterial(renderObject.handle, slot, material);
		if (!slotData) {
			return false;
		}

		auto &data = *slotData;
		if (shared && material) {
			data.baseColor = shared->data.baseColor;
			data.shadingMode = shared->data.shadingMode;
		} else if (overridePath && material) {
			data.baseColor = {1, 1, 1, 1};
			data.shadingMode = MaterialData::ShadingMode::LIT;
		}
		const auto scale = shared ? shared->data.uvScale : DirectX::XMFLOAT2{1, 1};
		const auto offset = shared ? shared->data.uvOffset : DirectX::XMFLOAT2{0, 0};
		data.uvScale = {meshRenderer.uvScale[0] * scale.x, meshRenderer.uvScale[1] * scale.y};
		data.uvOffset = {meshRenderer.uvOffset[0] * scale.x + offset.x,
		                 meshRenderer.uvOffset[1] * scale.y + offset.y};
	}
	return true;
}

SceneRenderer::ObjectUpdate SceneRenderer::PrepareRenderObject(
    SceneObjectId id, const std::filesystem::path &modelPath, Object &renderObject,
    bool modelsChanged, FrameAssets &cache) {
	const bool modelPathChanged = renderObject.modelPath != modelPath;

	if (renderObject.unavailable &&
	    !modelPathChanged &&
	    renderObject.failedCacheRevision == models_.GetCacheRevision()) {
		return ObjectUpdate::SKIP;
	}

	bool needsCreate = !world_->Contains(renderObject.handle) || modelPathChanged;
	ModelHandle model;

	if (needsCreate || modelsChanged) {
		model = cache.LoadModel(modelPath);

		if (!model && !needsCreate) {
			// 他のモデルの更新時にも、以前の有効な描画を保持する。
			model = renderObject.model;
		}

		if (!model) {
			if (modelLoadFailure_ == ModelLoadFailure::SKIP) {
				// 参照とシーンの値は保持し、古い形状を描き続けない。
				auto path = modelPath;
				world_->DestroyObject(renderObject.handle);
				renderObject = Object{
				    .modelPath = std::move(path),
				    .unavailable = true,
				    .failedCacheRevision = models_.GetCacheRevision(),
				};
				return ObjectUpdate::SKIP;
			}

			Logger::Error(std::format(
			    "SceneRenderer: 物体{}のモデル読み込みに失敗しました。",
			    id));
			return ObjectUpdate::FAILED;
		}

		needsCreate |= renderObject.model != model;
	}

	if (needsCreate) {
		auto newModelPath = modelPath;

		const auto handle = world_->CreateObject(model);

		if (!world_->Contains(handle)) {
			Logger::Error(std::format(
			    "SceneRenderer: 物体{}の描画物体作成に失敗しました。", id));
			return ObjectUpdate::FAILED;
		}

		// 新しい描画物体の作成に成功してから、以前の物体を削除する
		world_->DestroyObject(renderObject.handle);

		renderObject = Object{
		    .modelPath = std::move(newModelPath),
		    .handle = handle,
		    .model = model,
		};
	}
	return ObjectUpdate::READY;
}

bool SceneRenderer::ApplyObjectAppearance(SceneObjectId id, const SceneObject &object,
                                          const Object &renderObject,
                                          const DirectX::XMFLOAT4X4 &matrix) {
	if (!ApplyAnimationPose(id, object, renderObject))
		return false;
	// 親子の合成結果を、描画・選択・外接ボックスで共通に使用する。
	if (!world_->SetWorldMatrix(renderObject.handle, matrix)) {
		Logger::Error(
		    std::format("SceneRenderer: 物体{}のワールド変形を反映できませんでした。", id));
		return false;
	}

	if (!world_->SetColorTint(renderObject.handle,
	                          object.colorTint.value_or(ColorTint{}))) {
		Logger::Error(
		    std::format("SceneRenderer: 物体{}の色の設定が無効です。", id));
		return false;
	}
	return true;
}

bool SceneRenderer::SynchronizeObjects() {
	SceneHierarchy::WorldTransforms transforms;
	SceneActivity::States active;

	if (!SceneActivity::BuildStatesAndWorldTransforms(scene_, active, transforms)) {
		Logger::Error("SceneRenderer: 親子関係またはワールド変形が無効です。");
		return false;
	}

	FrameAssets cache(*this);

	if (!SynchronizeLighting(scene_, transforms, active, fallbackAmbient_, *world_)) {
		return false;
	}

	const auto revision = models_.GetReloadRevision();
	const bool modelsChanged = revision != modelRevision_;

	// 削除・非表示・モデルなしの物体を描画ワールドから取り除く
	for (auto it = objects_.begin(); it != objects_.end();) {
		const SceneObject *object = scene_.FindObject(it->first);

		if (!object || !active.at(it->first) || !object->IsRenderable()) {
			world_->DestroyObject(it->second.handle);
			it = objects_.erase(it);
		} else {
			++it;
		}
	}

	for (const auto &[id, object] : scene_.GetObjects()) {
		if (!active.at(id) || !object.IsRenderable()) {
			continue;
		}

		const auto &meshRenderer = *object.meshRenderer;
		if (!meshRenderer.IsValid()) {
			Logger::Error(
			    "SceneRenderer: Mesh Rendererの画像またはUV設定が無効です。");
			return false;
		}

		// 描画物体を作る前に、対応情報の格納先を確保する
		auto it = objects_.try_emplace(id).first;
		Object &renderObject = it->second;
		const auto update = PrepareRenderObject(
		    id, object.mesh->modelPath, renderObject, modelsChanged, cache);
		if (update == ObjectUpdate::SKIP)
			continue;
		if (update == ObjectUpdate::FAILED)
			return false;

		if (!ApplyMaterials(meshRenderer, renderObject, cache)) {
			return false;
		}

		if (!ApplyObjectAppearance(id, object, renderObject, transforms.at(id).matrix))
			return false;
	}

	modelRevision_ = revision;
	return true;
}

void SceneRenderer::Finalize() {
	// GPUの利用完了後に描画ワールドを解放する
	world_.reset();
	particles_.reset();
	particleBatches_.clear();
	animatorPoses_.clear();
	canvas_.reset();
	preparedPrefabs_.clear();
	buttonVisuals_.clear();
	objects_.clear();
	modelRevision_ = 0;
}

bool SceneRenderer::IsModelUnavailable(SceneObjectId id) const {
	const auto *object = scene_.FindObject(id);
	const auto found = objects_.find(id);
	return object && SceneActivity::IsActive(scene_, id) &&
	       object->IsRenderable() && found != objects_.end() &&
	       found->second.unavailable &&
	       found->second.modelPath == object->mesh->modelPath;
}

bool SceneRenderer::SetCameraPose(const CameraPose &pose) {
	if (!world_) {
		Logger::Error("SceneRenderer::SetCameraPose: 未初期化です。");
		return false;
	}

	return world_->SetCameraPose(pose);
}

SceneObjectId
SceneRenderer::Pick(float imageX, float imageY, float &distance,
                    std::span<const SceneObjectId> excluded) const {
	if (!world_) {
		return 0;
	}

	std::vector<RenderObjectHandle> excludedHandles;
	excludedHandles.reserve(excluded.size());

	for (const auto id : excluded) {
		if (const auto it = objects_.find(id); it != objects_.end()) {
			excludedHandles.push_back(it->second.handle);
		}
	}

	float hitDistance = 0;
	const auto handle =
	    world_->Pick(imageX, imageY, hitDistance, excludedHandles);

	if (!world_->Contains(handle)) {
		return 0;
	}

	for (const auto &[id, object] : objects_) {
		if (object.handle == handle) {
			distance = hitDistance;

			return id;
		}
	}

	return 0;
}

bool SceneRenderer::CreatePickingRay(float imageX, float imageY,
                                     Ray &ray) const {
	return world_ && world_->CreatePickingRay(imageX, imageY, ray);
}

bool SceneRenderer::GetCameraMatrices(DirectX::XMFLOAT4X4 &view,
                                      DirectX::XMFLOAT4X4 &projection) const {
	return world_ && world_->GetCameraMatrices(view, projection);
}

bool SceneRenderer::GetObjectBounds(
    SceneObjectId objectId, std::array<DirectX::XMFLOAT3, 8> &corners) const {
	const auto *object = scene_.FindObject(objectId);

	if (!world_ || !object || !SceneActivity::IsActive(scene_, objectId) ||
	    !object->IsRenderable()) {
		return false;
	}

	const auto it = objects_.find(objectId);

	if (it == objects_.end()) {
		return false;
	}

	return world_->GetObjectBounds(it->second.handle, corners);
}

bool SceneRenderer::AddDebugLine(const DebugLine &line) {
	return world_ && world_->AddDebugLine(line);
}

bool SceneRenderer::UpdateDebugLines() {
	if (!world_) {
		Logger::Error("SceneRenderer::UpdateDebugLines: 未初期化です。");
		return false;
	}

	try {
		return world_->UpdateDebugLines();
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("線の更新中に例外が発生しました: {}", error.what()));
		return false;
	}
}

bool SceneRenderer::SetCameraSettings(const CameraSettings &settings) {
	return world_ && world_->SetCameraSettings(settings);
}

bool SceneRenderer::SetCamera(const CameraPose &pose,
                              const CameraSettings &settings) {
	return SetCameraPose(pose) && SetCameraSettings(settings);
}

bool SceneRenderer::ReloadCanvasImage(const std::filesystem::path &path,
                                      std::string &error) {
	if (canvas_)
		return canvas_->ReloadImage(path, error);
	error.clear();
	return true;
}

bool SceneRenderer::SetUIButtonVisuals(
    std::span<const UIButtonVisual> visuals) {
	if (visuals.size() > CanvasLayout::kMaximumElements)
		return false;
	std::set<SceneObjectId> seen;

	for (const auto &visual : visuals) {
		const auto *object = scene_.FindObject(visual.object);
		if (!object || !object->button || !seen.insert(visual.object).second ||
		    visual.state < UIButtonVisual::State::NORMAL ||
		    visual.state > UIButtonVisual::State::DISABLED)
			return false;
	}

	std::vector<UIButtonVisual> candidate(visuals.begin(), visuals.end());
	buttonVisuals_.swap(candidate);
	return true;
}

bool SceneRenderer::UpdateSimulationEffects(const SceneSimulation &simulation,
                                            std::string &error) {
	std::vector<AnimatorDrawPose> poses;
	if (!simulation.GetAnimatorPoses(poses, error))
		return false;
	if (!SetAnimatorPoses(std::move(poses))) {
		error = "Could not apply animator poses for rendering.";
		return false;
	}

	return simulation.GetParticles(particleBatches_, error);
}

bool SceneRenderer::UpdateGameView(const SceneSimulation &simulation,
                                  std::string &error, int width, int height,
                                  std::optional<float> fallbackAmbient) {
	if (!UpdateSimulationEffects(simulation, error))
		return false;
	// UI、照明、カメラの設定を取り込んでから描画データを更新する。
	if (!SetUIButtonVisuals(simulation.GetUI().GetVisuals()) ||
	    (fallbackAmbient && !SetFallbackAmbient(*fallbackAmbient)) ||
	    !SetCamera(simulation.GetCameraPose(), simulation.GetCameraSettings()) ||
	    !Update(width, height)) {
		error = "Could not prepare the scene for rendering.";
		return false;
	}
	return true;
}

bool SceneRenderer::SetAnimatorPoses(std::vector<AnimatorDrawPose> poses) {
	std::map<SceneObjectId, AnimatorDrawPose> next;

	for (auto &pose : poses) {
		const auto *object = scene_.FindObject(pose.object);
		if (!object || !object->animator || !pose.model || !pose.pose)
			return false;

		// 1つの物体に適用する描画ポーズは1件だけ。
		if (!next.try_emplace(pose.object, std::move(pose)).second)
			return false;
	}

	animatorPoses_ = std::move(next);
	return true;
}
