#include "assets/AssetDependencies.h"
#include "graphics/material/MaterialAsset.h"
#include "graphics/model/ModelLoader.h"
#include "platform/windows/PathUtils.h"
#include <array>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
namespace fs = std::filesystem;

/// <summary>
/// glTFのURI参照をローカル相対パスへ変換する
/// </summary>
/// <param name="uri">外部ファイルのURI</param>
/// <returns>復号した相対パス。ネットワークや絶対参照は例外</returns>
fs::path DecodeUri(const std::string &uri) {
	std::string text;
	text.reserve(uri.size());

	for (size_t i = 0; i < uri.size(); ++i) {
		if (uri[i] == '%') {
			if (uri.size() - i < 3) {
				throw std::runtime_error("Invalid resource URI.");
			}
			const auto first = uri.data() + i + 1;
			const auto last = first + 2;
			unsigned int byte = 0;
			const auto parsed = std::from_chars(first, last, byte, 16);
			if (parsed.ec != std::errc{} || parsed.ptr != last)
				throw std::runtime_error("Invalid resource URI.");
			text += static_cast<char>(byte);
			i += 2;
		} else {
			text += uri[i];
		}
	}

	const auto path = PathUtils::FromUtf8(text);

	if (path.empty() || path.has_root_path() ||
	    text.find(':') != std::string::npos ||
	    text.find('\0') != std::string::npos) {
		throw std::runtime_error(
		    "Use relative local asset references before exporting.");
	}

	return path;
}

/// <summary>
/// 外部APIへ渡す参照先を検証し、実行ファイル基準の絶対パスへ揃える
/// </summary>
/// <param name="path">空でなくNULを含まないアセット参照</param>
/// <returns>正規化した絶対パス。入力が無効なら例外</returns>
fs::path ResolveAsset(const fs::path &path) {
	if (path.native().find(L'\0') != std::wstring::npos) {
		throw std::invalid_argument(
		    "Asset paths cannot contain null characters.");
	}

	return PathUtils::ResolveFromExecutable(path);
}

nlohmann::json ReadGltfDocument(const fs::path &model) {
	std::ifstream file(model, std::ios::binary);

	if (PathUtils::HasExtension(model, ".glb")) {
		std::array<std::uint32_t, 5> header{};
		file.read(reinterpret_cast<char *>(header.data()), sizeof(header));

		if (!file || header[0] != 0x46546c67 || header[1] != 2 ||
		    header[4] != 0x4e4f534a ||
		    fs::file_size(model) < sizeof(header) ||
		    header[3] > fs::file_size(model) - sizeof(header)) {
			throw std::runtime_error("Invalid GLB JSON chunk.");
		}

		std::string json(header[3], '\0');
		file.read(json.data(), static_cast<std::streamsize>(json.size()));

		if (!file) {
			throw std::runtime_error("Could not read GLB JSON.");
		}

		return nlohmann::json::parse(json);
	}
	return nlohmann::json::parse(file);
}

void CollectGltfReferences(const fs::path &model,
                           std::vector<fs::path> &files) {
	const auto document = ReadGltfDocument(model);
	for (const char *key : {"buffers", "images"}) {
		if (document.contains(key)) {
			for (const auto &item : document.at(key)) {
				if (item.contains("uri")) {
					const auto uri = item.at("uri").get<std::string>();

					if (uri.rfind("data:", 0) != 0) {
						files.push_back(model.parent_path() /
						                DecodeUri(uri));
					}
				}
			}
		}
	}
}

void CollectObjReferences(const fs::path &model,
                          std::vector<fs::path> &files) {
	std::ifstream file(model);

	if (!file) {
		throw std::runtime_error("Could not read OBJ material references.");
	}

	std::string line;

	while (std::getline(file, line)) {
		std::istringstream fields(line);
		std::string command;
		fields >> command;

		if (command != "mtllib") {
			continue;
		}

		std::string value;
		std::getline(fields, value);
		const auto first = value.find_first_not_of(" \t\r");

		if (first == std::string::npos) {
			continue;
		}

		value.erase(0, first);
		value.erase(value.find_last_not_of(" \t\r") + 1);
		const auto entire = PathUtils::FromUtf8(value);

		if (!entire.has_root_path() &&
		    fs::is_regular_file(model.parent_path() / entire)) {
			files.push_back(model.parent_path() / entire);
		} else {
			std::istringstream names(value);
			std::string name;

			while (names >> std::quoted(name)) {
				if (name.starts_with('#')) {
					break;
				}

				const auto path = PathUtils::FromUtf8(name);

				if (path.has_root_path() ||
				    name.find(':') != std::string::npos) {
					throw std::runtime_error(
					    "Use relative material paths in OBJ files.");
				}

				files.push_back(model.parent_path() / path);
			}
		}
	}
}

std::vector<fs::path>
FindMissingModelDependencies(const std::vector<fs::path> &files) {
	// 外部バッファなどが欠けるとモデル全体を読み込めないため、
	// 先に調べたファイル参照から具体的な原因を伝える。
	std::vector<fs::path> missing;
	std::set<fs::path> seen;
	for (const auto &file : files) {
		const auto normalized = file.lexically_normal();
		if (!seen.insert(normalized).second)
			continue;
		std::error_code status;
		if (!fs::is_regular_file(file, status) &&
		    (!status || status == std::errc::no_such_file_or_directory ||
		     status == std::errc::not_a_directory)) {
			missing.push_back(normalized);
		}
	}
	return missing;
}
} // namespace

std::string AssetDependencies::DescribeMissingModelDependency(const fs::path &file) {
	return "Model dependency is missing or is not a regular file: " +
	       PathUtils::ToUtf8(file);
}

AssetDependencies::MissingModelDependencies::MissingModelDependencies(
    std::vector<fs::path> files)
    : std::runtime_error([&] {
	      std::string message;
	      for (const auto &file : files) {
		      if (!message.empty())
			      message += '\n';
		      message += DescribeMissingModelDependency(file);
	      }
	      return message;
      }()),
      paths(std::move(files)) {
}

std::vector<std::filesystem::path>
AssetDependencies::ModelFiles(const std::filesystem::path &input,
                              std::vector<fs::path> *absoluteReferences) {
	const auto model = ResolveAsset(input);
	std::vector<fs::path> files{model};

	if (!fs::is_regular_file(model)) {
		throw std::runtime_error("Model file is missing or is not a regular file: " +
		                         PathUtils::ToUtf8(model));
	}

	if (PathUtils::HasExtension(model, ".gltf") ||
	    PathUtils::HasExtension(model, ".glb")) {
		CollectGltfReferences(model, files);
	} else if (PathUtils::HasExtension(model, ".obj")) {
		CollectObjReferences(model, files);
	} else {
		throw std::runtime_error("Export supports GLB, glTF and OBJ models.");
	}

	ModelData data;
	if (!ModelLoader::Load(model, data)) {
		auto missing = FindMissingModelDependencies(files);
		if (!missing.empty())
			throw MissingModelDependencies(std::move(missing));
		throw std::runtime_error("Could not load model: " +
		                         PathUtils::ToUtf8(model));
	}

	for (const auto &material : data.materials) {
		if (material.baseColorTexture.source == TextureSource::FILE) {
			files.push_back(material.baseColorTexture.filePath);

			if (absoluteReferences && material.baseColorTextureUsesAbsolutePath) {
				absoluteReferences->push_back(material.baseColorTexture.filePath);
			}
		}
	}

	return files;
}

std::vector<std::filesystem::path>
AssetDependencies::MaterialFiles(const std::filesystem::path &path) {
	const auto file = ResolveAsset(path);
	MaterialAsset asset;
	std::string error;
	if (!MaterialSerializer::IsPath(file) || !MaterialSerializer::Load(file, asset, error))
		throw std::runtime_error("Invalid material: " + PathUtils::ToUtf8(file) + ": " + error);
	const auto texture = asset.GetBaseColorTexturePath(file).lexically_normal();
	if (texture.empty())
		return {file};
	ResolveTexture(texture);
	return {file, texture};
}

std::filesystem::path
AssetDependencies::ResolveTexture(const std::filesystem::path &path) {
	if (!PathUtils::IsImageFile(path)) {
		throw std::invalid_argument("Unsupported image texture extension.");
	}

	return ResolveAsset(path);
}

std::filesystem::path
AssetDependencies::ResolveAudio(const std::filesystem::path &path) {
	if (!PathUtils::HasExtension(path, ".wav"))
		throw std::invalid_argument("Unsupported audio extension. Use WAV.");
	return ResolveAsset(path);
}
