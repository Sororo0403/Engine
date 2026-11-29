#include "scene/SceneLighting.h"

#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <cmath>
#include <format>
#include <utility>

namespace {
bool ReportLightError(std::string &error, std::string message, SceneObjectId id,
                      SceneObjectId *invalidObject) {
	error = std::move(message);
	if (invalidObject) {
		*invalidObject = id;
	}
	return false;
}
} // namespace

bool SceneLighting::CollectDirectionalLights(
    const Scene &scene, const SceneHierarchy::WorldTransforms &transforms,
    const SceneActivity::States &active, float fallbackAmbient,
    DirectionalLightsData &lights, ShadowSettings &shadows, std::string &error,
    SceneObjectId *invalidObject) {
	error.clear();
	if (invalidObject)
		*invalidObject = 0;

	const auto &settings = scene.GetLighting();
	DirectionalLightsData result;
	result.ambient = settings ? settings->ambient : fallbackAmbient;
	ShadowSettings shadow;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.directionalLight)
			continue;

		const auto &light = *object.directionalLight;
		if (!active.at(id))
			continue;

		const bool valid = light.IsValid();
		if (!valid || result.count == result.lights.size()) {
			auto message = !valid
			            ? "Directional Light settings are invalid."
			            : std::format("At most {} Directional Lights can be active at once.",
			                          result.lights.size());
			return ReportLightError(error, std::move(message), id, invalidObject);
		}

		DirectX::XMFLOAT3 direction;
		DirectX::XMStoreFloat3(
		    &direction, DirectX::XMVector3Rotate(
		                    DirectX::XMVectorSet(0, 0, 1, 0),
		                    DirectX::XMLoadFloat4(&transforms.at(id).rotation)));
		if (light.shadows.enabled && result.shadowIndex < 0) {
			result.shadowIndex = static_cast<std::int32_t>(result.count);
			shadow = light.shadows;
		}

		result.lights[result.count++] = {
		    direction, light.intensity, {light.color[0], light.color[1], light.color[2]}};
	}


	lights = result;
	shadows = shadow;
	return true;
}

bool SceneLighting::CollectPointLights(const Scene &scene,
                                       const SceneHierarchy::WorldTransforms &transforms,
                                       const SceneActivity::States &active,
                                       std::vector<PointLightData> &lights,
                                       std::string &error,
                                       SceneObjectId *invalidObject) {
	error.clear();

	if (invalidObject) {
		*invalidObject = 0;
	}

	std::vector<PointLightData> result;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.pointLight || !active.at(id)) {
			continue;
		}

		const auto &value = *object.pointLight;
		const bool valid = value.IsValid();
		if (!valid || result.size() >= PointLightData::kMaximumLights) {
			auto message = !valid
			            ? "Point Light settings are invalid."
			            : std::format(
			                  "At most {} Point Lights can be active at once.",
			                  PointLightData::kMaximumLights);
			return ReportLightError(error, std::move(message), id, invalidObject);
		}

		PointLightData light{transforms.at(id).GetPosition(),
		                     value.range,
		                     {value.color[0], value.color[1], value.color[2]},
		                     value.intensity};
		if (!light.IsValid()) {
			return ReportLightError(error, "Point Light world position is invalid.", id, invalidObject);
		}

		result.push_back(light);
	}

	lights.swap(result);
	return true;
}

bool SceneLighting::CollectSpotLights(const Scene &scene,
                                      const SceneHierarchy::WorldTransforms &transforms,
                                      const SceneActivity::States &active,
                                      std::vector<SpotLightData> &lights,
                                      std::string &error,
                                      SceneObjectId *invalidObject) {
	error.clear();

	if (invalidObject) {
		*invalidObject = 0;
	}

	std::vector<SpotLightData> result;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.spotLight || !active.at(id)) {
			continue;
		}

		const auto &value = *object.spotLight;
		const bool valid = value.IsValid();
		if (!valid || result.size() >= SpotLightData::kMaximumLights) {
			auto message = !valid
			            ? "Spot Light settings are invalid."
			            : std::format(
			                  "At most {} Spot Lights can be active at once.",
			                  SpotLightData::kMaximumLights);
			return ReportLightError(error, std::move(message), id, invalidObject);
		}

		const auto &world = transforms.at(id);
		DirectX::XMFLOAT3 direction;
		DirectX::XMStoreFloat3(
		    &direction, DirectX::XMVector3Normalize(DirectX::XMVector3Rotate(
		                    DirectX::XMVectorSet(0, 0, 1, 0),
		                    DirectX::XMLoadFloat4(&world.rotation))));
		SpotLightData light{
		    world.GetPosition(),
		    value.range,
		    direction,
		    std::cos(DirectX::XMConvertToRadians(value.innerAngle * .5f)),
		    {value.color[0], value.color[1], value.color[2]},
		    value.intensity,
		    std::cos(DirectX::XMConvertToRadians(value.outerAngle * .5f))};
		if (!light.IsValid()) {
			return ReportLightError(error, "Spot Light world position or direction is invalid.", id, invalidObject);
		}

		result.push_back(light);
	}

	lights.swap(result);
	return true;
}
