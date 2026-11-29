#include "graphics/material/MaterialAsset.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include <array>
#include <format>
#include <json.hpp>
#include <stdexcept>

namespace {
constexpr char kMaterialFormat[] = "EngineMaterial";
constexpr int kMaterialVersion = 2;
constexpr char kLitShading[] = "Lit";
constexpr char kUnlitShading[] = "Unlit";

template <std::size_t Count>
std::array<float, Count> ReadMaterialValues(const nlohmann::json &document, const char *key) {
	const auto &array = document.at(key);
	if (!array.is_array() || array.size() != Count) {
		throw std::runtime_error(std::format("Material {} must be an array of {} numbers.", key, Count));
	}

	std::array<float, Count> result{};
	for (std::size_t i = 0; i < Count; ++i) {
		const auto &value = array[i];
		if (!value.is_number()) {
			throw std::runtime_error(std::format("Material {}[{}] must be a number.", key, i));
		}
		result[i] = value.get<float>();
	}
	return result;
}
const char *MaterialValidationError(const MaterialAsset &asset) {
	if (!asset.data.IsValid()) {
		return "Invalid material parameters.";
	}

	const auto &path = asset.baseColorTexture;
	const auto &text = path.native();
	if (path.has_root_path() || text.find(L'\0') != std::wstring::npos ||
	    text.find(L':') != std::wstring::npos) {
		return "Material baseColorTexture must be a valid relative path or empty.";
	}
	return nullptr;
}
} // namespace

bool MaterialAsset::IsValid() const {
	return MaterialValidationError(*this) == nullptr;
}

bool MaterialSerializer::IsPath(const std::filesystem::path &path) {
	return (!path.has_root_path() || path.is_absolute()) &&
	       PathUtils::HasTypedJsonExtension(path, ".material");
}

bool MaterialSerializer::Serialize(const MaterialAsset &asset,
                                   std::string &text, std::string &error) {
	try {
		if (const auto *problem = MaterialValidationError(asset)) {
			throw std::runtime_error(problem);
		}

		const auto &v = asset.data;
		nlohmann::json json{
		    {"format", kMaterialFormat},
		    {"version", kMaterialVersion},
		    {"shading", v.shadingMode == MaterialData::ShadingMode::UNLIT
		                    ? kUnlitShading
		                    : kLitShading},
		    {"baseColor",
		     {v.baseColor.x, v.baseColor.y, v.baseColor.z, v.baseColor.w}},
		    {"uvScale", {v.uvScale.x, v.uvScale.y}},
		    {"uvOffset", {v.uvOffset.x, v.uvOffset.y}},
		    {"baseColorTexture", PathUtils::ToUtf8(asset.baseColorTexture)}};
		auto serialized = json.dump(2) + '\n';
		text.swap(serialized);
		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

bool MaterialSerializer::Load(const std::filesystem::path &path,
                              MaterialAsset &asset, std::string &error) {
	try {
		auto file = FileUtils::OpenBinaryInput(PathUtils::ResolveFromExecutable(path),
		                                       "Could not open the material file.");
		const auto json = nlohmann::json::parse(file);

		if (json.at("format") != kMaterialFormat ||
		    !json.at("version").is_number_integer() ||
		    json.at("version") != kMaterialVersion) {
			throw std::runtime_error("Unsupported material format or version.");
		}

		const auto color = ReadMaterialValues<4>(json, "baseColor");
		const auto scale = ReadMaterialValues<2>(json, "uvScale");
		const auto offset = ReadMaterialValues<2>(json, "uvOffset");
		MaterialAsset loaded;

		const auto shading = json.at("shading").get<std::string>();
		if (shading == kLitShading) {
			loaded.data.shadingMode = MaterialData::ShadingMode::LIT;
		} else if (shading == kUnlitShading) {
			loaded.data.shadingMode = MaterialData::ShadingMode::UNLIT;
		} else {
			throw std::runtime_error("Unsupported material shading mode.");
		}

		loaded.data.baseColor = {color[0], color[1], color[2], color[3]};
		loaded.data.uvScale = {scale[0], scale[1]};
		loaded.data.uvOffset = {offset[0], offset[1]};
		loaded.baseColorTexture =
		    PathUtils::FromUtf8(json.at("baseColorTexture").get<std::string>());

		if (const auto *problem = MaterialValidationError(loaded)) {
			throw std::runtime_error(problem);
		}

		asset = std::move(loaded);
		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

bool MaterialSerializer::Save(const std::filesystem::path &path,
                              const MaterialAsset &asset, std::string &error,
                              bool overwrite) {
	std::string text;

	if (!Serialize(asset, text, error)) {
		return false;
	}

	return FileUtils::WriteTextAtomically(path, text, error, overwrite);
}
