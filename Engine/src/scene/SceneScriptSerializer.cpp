#include "SceneScriptSerializer.h"

#include "gameplay/ScriptComponent.h"
#include "platform/windows/PathUtils.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>

using Json = nlohmann::json;

Json SceneScriptSerializer::Write(const ScriptComponent &script) {
	Json references = Json::array();
	for (const auto &[name, target] : script.references)
		references.push_back({{"name", name}, {"target", target}});
	const auto writePaths = [](const auto &paths) {
		Json entries = Json::array();
		for (const auto &[name, path] : paths) {
			entries.push_back({{"name", name}, {"path", PathUtils::ToUtf8(path)}});
		}
		return entries;
	};
	return {
	    {"asset", PathUtils::ToUtf8(script.asset)},
	    {"enabled", script.enabled},
	    {"state", Json::parse(script.initialState)},
	    {"references", std::move(references)},
	    {"prefabs", writePaths(script.prefabs)},
	    {"scenes", writePaths(script.scenes)}};
}

ScriptComponent SceneScriptSerializer::Read(const Json &value) {
	if (!value.at("asset").is_string() ||
	    !value.at("enabled").is_boolean() ||
	    !value.at("state").is_object() ||
	    !value.at("references").is_array() ||
	    value.at("references").size() >
	        ScriptComponent::kMaximumReferences)
		throw std::runtime_error("Lua Script fields are invalid.");
	ScriptComponent script;
	script.asset =
	    PathUtils::FromUtf8(value.at("asset").get<std::string>());
	script.enabled = value.at("enabled").get<bool>();
	script.initialState = value.at("state").dump();

	for (const auto &reference : value.at("references")) {
		if (!reference.at("name").is_string() ||
		    !reference.at("target").is_number_unsigned())
			throw std::runtime_error(
			    "Script object reference is invalid.");
		script.references.emplace_back(
		    reference.at("name").get<std::string>(),
		    reference.at("target").get<SceneObjectId>());
	}

	const auto readPaths = [](const Json &entries, std::size_t limit,
	                          const char *fieldsError, const char *entryError,
	                          auto &paths) {
		if (!entries.is_array() || entries.size() > limit) {
			throw std::runtime_error(fieldsError);
		}
		for (const auto &entry : entries) {
			if (!entry.at("name").is_string() || !entry.at("path").is_string()) {
				throw std::runtime_error(entryError);
			}
			paths.emplace_back(entry.at("name").get<std::string>(),
			                   PathUtils::FromUtf8(entry.at("path").get<std::string>()));
		}
	};
	readPaths(value.at("prefabs"), ScriptComponent::kMaximumPrefabs,
	          "Script Prefab fields are invalid.", "Script Prefab reference is invalid.",
	          script.prefabs);
	readPaths(value.at("scenes"), ScriptComponent::kMaximumScenes,
	          "Script Scene fields are invalid.", "Script Scene reference is invalid.",
	          script.scenes);

	if (!script.IsValid())
		throw std::runtime_error(
		    "Lua Script settings are invalid.");
	return script;
}
