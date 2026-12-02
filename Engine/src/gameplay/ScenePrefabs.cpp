#include "gameplay/ScenePrefabs.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include <Windows.h>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace {
struct PathLess {
	bool operator()(const std::filesystem::path &a,
	                const std::filesystem::path &b) const {
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) ==
		       CSTR_LESS_THAN;
	}
};

std::filesystem::path Normalize(const std::filesystem::path &path) {
	return PathUtils::ResolveFromExecutable(path)
	    .lexically_normal()
	    .make_preferred();
}
} // namespace

struct ScenePrefabs::Data {
	std::map<std::filesystem::path, std::shared_ptr<const Scene>, PathLess>
	    assets;
	std::vector<std::shared_ptr<const Scene>> scenes;
	std::size_t bytes = 0, objects = 0;

	static void CollectReferences(const Scene &source, const Data *existing,
	                              std::set<std::filesystem::path, PathLess> &visited,
	                              std::vector<std::filesystem::path> &pending);
	std::shared_ptr<const Scene> LoadTemplate(const std::filesystem::path &current);
};

void ScenePrefabs::Data::CollectReferences(
    const Scene &source, const Data *existing,
    std::set<std::filesystem::path, PathLess> &visited,
    std::vector<std::filesystem::path> &pending) {
	for (const auto &[id, o] : source.GetObjects()) {
		(void)id;
		if (!o.script || o.script->prefabs.empty())
			continue;
		if (!o.script->IsValid())
			throw std::runtime_error(
			    "Script Prefab references are invalid.");
		for (const auto &[name, path] : o.script->prefabs) {
			(void)name;
			if (path.empty())
				continue;
			auto key = Normalize(path);
			// 読み込み済みのPrefabには入れ子の参照も含まれる。
			if ((!existing || !existing->assets.contains(key)) &&
			    visited.insert(key).second)
				pending.push_back(std::move(key));
		}
	}
}

std::shared_ptr<const Scene>
ScenePrefabs::Data::LoadTemplate(const std::filesystem::path &current) {
	if (assets.size() >= kMaximumAssets)
		throw std::runtime_error("Prefab asset limit of 256 exceeded.");
	const auto size = std::filesystem::file_size(current);
	if (size > kMaximumFileBytes ||
	    size > kMaximumTotalBytes - bytes)
		throw std::runtime_error("Prefab data exceeds the 32 MiB file "
		                         "/ 64 MiB total limit.");
	std::ifstream file(current, std::ios::binary);
	std::string text(static_cast<std::size_t>(size), '\0');
	if (!file ||
	    !file.read(text.data(),
	               static_cast<std::streamsize>(text.size())) ||
	    file.peek() != std::char_traits<char>::eof())
		throw std::runtime_error(
		    "Could not read a complete Prefab file.");
	auto loaded = std::make_shared<Scene>();
	std::string issue;
	if (!PrefabSerializer::Deserialize(text, current, *loaded, issue))
		throw std::runtime_error(issue);
	if (loaded->GetObjects().size() >
	    kMaximumTemplateObjects - objects)
		throw std::runtime_error(
		    "Prefab templates exceed 4096 total objects.");
	bytes += text.size();
	objects += loaded->GetObjects().size();
	assets.emplace(current, loaded);
	scenes.push_back(loaded);
	return loaded;
}

bool ScenePrefabs::Configure(const Scene &scene, bool preserve,
                             std::string &error) {
	std::filesystem::path current;

	try {
		const auto *existing = preserve ? data_.get() : nullptr;
		std::vector<std::filesystem::path> pending;
		std::set<std::filesystem::path, PathLess> visited;
		Data::CollectReferences(scene, existing, visited, pending);
		if (existing && pending.empty()) {
			error.clear();
			return true;
		}
		auto next = existing ? std::make_shared<Data>(*existing)
		                     : std::make_shared<Data>();

		for (std::size_t i = 0; i < pending.size(); ++i) {
			current = pending[i];
			const auto loaded = next->LoadTemplate(current);
			Data::CollectReferences(*loaded, existing, visited, pending);
		}

		data_ = std::move(next);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error =
		    "Prefab '" + PathUtils::ToUtf8(current) + "': " + exception.what();
		return false;
	}
}

std::shared_ptr<const Scene>
ScenePrefabs::Find(const std::filesystem::path &path) const {
	try {
		if (!data_ || path.empty())
			return {};
		const auto found = data_->assets.find(Normalize(path));
		return found == data_->assets.end() ? std::shared_ptr<const Scene>{}
		                                    : found->second;
	} catch (...) {
		return {};
	}
}

std::span<const std::shared_ptr<const Scene>> ScenePrefabs::GetScenes() const {
	return data_ ? std::span<const std::shared_ptr<const Scene>>{data_->scenes}
	             : std::span<const std::shared_ptr<const Scene>>{};
}
