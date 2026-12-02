#include "gameplay/ScriptComponent.h"
#include "platform/windows/PathUtils.h"
#include "scripting/LuaScript.h"
#include <set>

namespace {
bool RegisterBindingName(const std::string &name, std::set<std::string> &names) {
	return !name.empty() && name.size() <= ScriptComponent::kMaximumReferenceNameBytes &&
	       name.find('\0') == std::string::npos && names.insert(name).second;
}

bool HasValidAssetBindings(const decltype(ScriptComponent::prefabs) &bindings,
                           std::string_view extension) {
	std::set<std::string> names;
	for (const auto &[name, path] : bindings) {
		if (!RegisterBindingName(name, names))
			return false;
		if (!path.empty() &&
		    (!PathUtils::HasTypedJsonExtension(path, extension) ||
		     path.native().find(L'\0') != std::wstring::npos ||
		     (path.has_root_path() && !path.is_absolute())))
			return false;
	}
	return true;
}
} // namespace

bool ScriptComponent::IsValid() const {
	if ((!asset.empty() && (!PathUtils::HasExtension(asset, ".lua") ||
	                        asset.native().find(L'\0') != std::wstring::npos ||
	                        (asset.has_root_path() && !asset.is_absolute()))) ||
	    references.size() > kMaximumReferences ||
	    prefabs.size() > kMaximumPrefabs || scenes.size() > kMaximumScenes)
		return false;
	std::string normalized, error;
	if (!LuaScript::NormalizeState(initialState, normalized, error))
		return false;
	std::set<std::string> names;

	for (const auto &[name, id] : references) {
		(void)id;
		if (!RegisterBindingName(name, names))
			return false;
	}

	return HasValidAssetBindings(prefabs, ".prefab") &&
	       HasValidAssetBindings(scenes, ".scene");
}
