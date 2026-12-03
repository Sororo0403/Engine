#include "panels/HierarchyFilter.h"

#include "scene/SceneObject.h"
#include <algorithm>
#include <charconv>
#include <iterator>
#include <string_view>

namespace {
using Component = HierarchyFilter::Component;

template <auto Member>
bool HasComponent(const SceneObject &object) {
	return (object.*Member).has_value();
}

struct ComponentFilter {
	Component component{};
	bool (*matches)(const SceneObject &) = nullptr;
};

constexpr ComponentFilter kComponentFilters[] = {
	{Component::ALL, [](const SceneObject &) {
		     return true;
	     }},
	{Component::COLLIDER, &HasComponent<&SceneObject::collider>},
	{Component::CHARACTER, &HasComponent<&SceneObject::character>},
	{Component::CAMERA, &HasComponent<&SceneObject::camera>},
	{Component::FOLLOW_CAMERA, &HasComponent<&SceneObject::followCamera>},
	{Component::RESPAWN, &HasComponent<&SceneObject::respawn>},
	{Component::MESH, &HasComponent<&SceneObject::mesh>},
	{Component::MESH_RENDERER, &HasComponent<&SceneObject::meshRenderer>},
	{Component::COLOR_TINT, &HasComponent<&SceneObject::colorTint>},
	{Component::ANIMATION_PLAYER, [](const SceneObject &object) {
		     return object.animationClip && object.animationClip->usesAsset;
	     }},
	{Component::ANIMATOR, &HasComponent<&SceneObject::animator>},
	{Component::AUDIO_LISTENER, &HasComponent<&SceneObject::audioListener>},
	{Component::AUDIO_SOURCE, &HasComponent<&SceneObject::audioSource>},
	{Component::CANVAS, &HasComponent<&SceneObject::canvas>},
	{Component::DIRECTIONAL_LIGHT, &HasComponent<&SceneObject::directionalLight>},
	{Component::LUA_SCRIPT, &HasComponent<&SceneObject::script>},
	{Component::MOTION_PATH, &HasComponent<&SceneObject::motionPath>},
	{Component::PARTICLE_EMITTER, &HasComponent<&SceneObject::particleEmitter>},
	{Component::POINT_LIGHT, &HasComponent<&SceneObject::pointLight>},
	{Component::PREFAB_INSTANCE, &HasComponent<&SceneObject::prefabLink>},
	{Component::RECT_TRANSFORM, &HasComponent<&SceneObject::rectTransform>},
	{Component::RIGID_BODY, &HasComponent<&SceneObject::rigidBody>},
	{Component::SPOT_LIGHT, &HasComponent<&SceneObject::spotLight>},
	{Component::TRANSFORM_ANIMATION, &HasComponent<&SceneObject::transformAnimation>},
	{Component::TRIGGER_ACTIONS, &HasComponent<&SceneObject::triggerActions>},
	{Component::UI_BUTTON, &HasComponent<&SceneObject::button>},
	{Component::UI_IMAGE, &HasComponent<&SceneObject::image>},
	{Component::UI_TEXT, &HasComponent<&SceneObject::text>},
};
} // namespace

HierarchyFilter::Prepared HierarchyFilter::Prepare() const {
	Prepared result;
	result.query = text;
	result.hiddenOnly = hiddenOnly;
	result.component = component;
	const auto trim = [](std::string_view value) {
		constexpr std::string_view spaces = " \t\r\n";
		const auto first = value.find_first_not_of(spaces);
		return first == std::string_view::npos
		           ? std::string_view{}
		           : value.substr(first,
		                          value.find_last_not_of(spaces) - first + 1);
	};
	const auto query = trim(text);

	if (text.starts_with("tag:")) {
		result.search = Prepared::Search::TAG;
		result.query.remove_prefix(4);
	} else if (query.size() >= 3 && (query[0] == 'i' || query[0] == 'I') &&
	           (query[1] == 'd' || query[1] == 'D') && query[2] == ':') {
		result.search = Prepared::Search::ID;
		const auto number = trim(query.substr(3));
		if (!number.empty()) {
			const auto end = number.data() + number.size();
			const auto parsed = std::from_chars(number.data(), end, result.requestedId);
			if (parsed.ec != std::errc{} || parsed.ptr != end) {
				result.requestedId = 0;
			}
		}
	}
	return result;
}

bool HierarchyFilter::Prepared::Matches(SceneObjectId id,
                                        const SceneObject &object) const {
	if (id == 0 || (hiddenOnly && !object.IsHidden())) {
		return false;
	}

	switch (search) {
	case Search::TAG:
		if (object.tag.empty() || object.tag != query)
			return false;
		break;
	case Search::ID:
		if (id != requestedId)
			return false;
		break;
	case Search::NAME:
		const std::string_view name =
		    object.name.empty() ? std::string_view{"Object"} : object.name;
		if (name.find(query) == std::string_view::npos)
			return false;
		break;
	}

	const auto filter = std::ranges::find(kComponentFilters, component,
	                                      &ComponentFilter::component);
	return filter != std::end(kComponentFilters) && filter->matches(object);
}

void HierarchyFilter::Clear() noexcept {
	text.clear();
	hiddenOnly = false;
	component = Component::ALL;
}
