#include "export/GameExporter.h"
#include "animation/AnimationClipAsset.h"
#include "assets/AssetDependencies.h"
#include "assets/ImageValidation.h"
#include "assets/SceneDependencyGraph.h"
#include "audio/WaveReader.h"
#include "files/OutputDirectory.h"
#include "graphics/material/MaterialAsset.h"
#include "gameplay/SceneScripts.h"
#include "gameplay/SceneSimulation.h"
#include "gameplay/SceneValidation.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/TextRasterizer.h"
#include "scene/PrefabSerializer.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneSerializer.h"
#include "scripting/LuaScript.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <exception>
#include <format>
#include <fstream>
#include <json.hpp>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;

constexpr std::array kRuntimeBinaries{
    L"dxcompiler.dll", L"dxil.dll", L"GameInputRedist.dll",
    L"GameInputRawInputProxy.exe",
    L"msvcp140.dll", L"vcruntime140.dll", L"vcruntime140_1.dll"};
constexpr std::array kRuntimeShaders{
    L"shaders/mesh/Mesh.VS.hlsl", L"shaders/mesh/Mesh.PS.hlsl",
    L"shaders/mesh/Mesh.hlsli",
    L"shaders/mesh/Shadow.VS.hlsl", L"shaders/mesh/SkinnedMesh.VS.hlsl",
    L"shaders/mesh/SkinnedShadow.VS.hlsl", L"shaders/mesh/Skinning.hlsli",
    L"shaders/particles/Particle.VS.hlsl", L"shaders/particles/Particle.PS.hlsl",
    L"shaders/ui/Canvas.VS.hlsl", L"shaders/ui/Canvas.PS.hlsl"};

/// <summary>
/// Windowsのパス文字列を大文字・小文字を区別せず順序付けする
/// </summary>
struct PathLess {
	bool operator()(const fs::path &a, const fs::path &b) const {
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) ==
		       CSTR_LESS_THAN;
	}
};

/// <summary>
/// リソース参照の別名やリンクによる外部依存を拒否し、通常ファイルを確認する
/// </summary>
/// <param name="root">リソースの正規化済みルート</param>
/// <param name="input">検証する絶対パス</param>
/// <returns>正規化した通常ファイル</returns>
fs::path ResourceFile(const fs::path &root, const fs::path &input) {
	if (input.native().find(L'\0') != std::wstring::npos) {
		throw std::runtime_error(
		    "Resource paths cannot contain null characters.");
	}

	for (auto part = input; part.has_filename(); part = part.parent_path()) {
		const auto attributes = GetFileAttributesW(part.c_str());

		if (attributes != INVALID_FILE_ATTRIBUTES &&
		    (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
			throw std::runtime_error("Copy linked resources into the resources "
			                         "folder before exporting.");
		}
	}

	const auto path = fs::canonical(input);
	const auto relative = PathUtils::RelativeInside(root, path);

	if (relative.empty() || !fs::is_regular_file(path)) {
		throw std::runtime_error("A resource is not a regular file.");
	}

	if (std::any_of(relative.begin(), relative.end(), [](const auto &part) {
	        return part.native().find(L':') != std::wstring::npos;
	    })) {
		throw std::runtime_error("Resource paths cannot contain streams.");
	}

	return path;
}

/// <summary>
/// 正規化した参照先が、指定したフォルダの内側にあるか判定する
/// </summary>
/// <param name="root">基準フォルダの絶対パス</param>
/// <param name="path">判定する絶対パス</param>
/// <returns>true:同じ場所または配下 false:別のフォルダ</returns>
bool IsInside(const fs::path &root, const fs::path &path) {
	try {
		PathUtils::RelativeInside(root, path);
		return true;
	} catch (const std::runtime_error &) {
		return false;
	}
}

/// <summary>
/// シミュレーションを検証できないときも、外部クリップの割り当てを確認する
/// </summary>
void CheckAnimationBindings(AnimationClipComponent player, const fs::path &path,
                            const std::map<SceneObjectId, SceneObject> &objects) {
	player.asset = path;
	AnimationClipComponent clip;
	std::string error;
	if (!AnimationClipAsset::Resolve(player, clip, error))
		throw std::runtime_error(error);

	if (const auto issue = SceneValidation::InspectAnimationTargets(clip, objects);
	    !issue.empty())
		throw std::runtime_error(std::string(issue));
}

/// <summary>
/// Runtimeの確認情報を厳密に読み、構成と対応形式を照合する。不正な場合は再ビルドの案内を含む例外
/// </summary>
/// <param name="directory">正規化済みのRuntime取得元</param>
void ValidateRuntimeBuild(const fs::path &directory) {
	std::ifstream file(directory / L"Runtime.build.json", std::ios::binary);

	if (!file) {
		throw std::runtime_error(
		    "Runtime build information could not be read. Rebuild Release "
		    "Runtime before exporting.");
	}

	try {
		const auto build = nlohmann::json::parse(file);
		const auto configuration = build.at("configuration").get<std::string>();
		const auto architecture = build.at("architecture").get<std::string>();

		if (configuration != "Release" || architecture != "x64") {
			throw std::runtime_error(
			    "A Release x64 Runtime build is required. Rebuild Release "
			    "Runtime before exporting.");
		}

		std::string mismatch;
		const auto compareVersion = [&](const char *field, const char *label, int expected) {
			const auto version = build.find(field);
			if (version != build.end() && version->is_number_integer() &&
			    *version == expected) {
				return;
			}
			const auto actual = version == build.end() ? "missing"
			                    : version->is_number_integer() ? version->dump() : "invalid";
			mismatch += std::format("\n{}: Runtime {}, Editor {}.", label, actual, expected);
		};
		compareVersion("gameConfigVersion", "Game settings", GameConfig::kCurrentVersion);
		compareVersion("sceneVersion", "Scene format", SceneSerializer::kCurrentVersion);
		compareVersion("scriptApiVersion", "Lua API", LuaScript::kApiVersion);
		if (!mismatch.empty()) {
			throw std::runtime_error(
			    "Runtime versions do not match the Editor." + mismatch +
			    "\nRebuild Release x64 Runtime before exporting.");
		}
		const auto debugLines = build.find("requiresDebugLineShaders");
		if (debugLines == build.end() || !debugLines->is_boolean() ||
		    debugLines->get<bool>()) {
			throw std::runtime_error(
			    "Runtime must run without debug line shaders. Rebuild Release "
			    "x64 Runtime before exporting.");
		}
	} catch (const nlohmann::json::exception &) {
		throw std::runtime_error(
		    "Runtime build information is invalid. Rebuild Release Runtime "
		    "before exporting.");
	}
}

/// <summary>
/// 取得元と、それに対応するパッケージ内の名前空間を保持する
/// </summary>
struct AssetSource {
	fs::path directory;
	fs::path output;
	bool used = false;
};

/// <summary>
/// 配布先に含められないモデルの依存ファイルと理由を保持する
/// </summary>
class ModelDependencyExportError : public std::runtime_error {
  public:
	using Failure = std::pair<fs::path, std::string>;

	explicit ModelDependencyExportError(std::vector<Failure> items)
	    : std::runtime_error(items.front().second),
	      failures(std::move(items)) {
	}

	std::vector<Failure> failures;
};

/// <summary>
/// 取得元ごとに素材と依存ファイルを登録する
/// </summary>
constexpr unsigned kImageAndParticleTextureLimit = 4096;

class Assets {
	using FileMap = std::map<fs::path, fs::path, PathLess>;
	struct RegisteredFile {
		fs::path reference;
		FileMap::const_iterator entry{};
	};

  public:
	explicit Assets(fs::path root) {
		if (!fs::is_directory(root)) {
			throw std::invalid_argument("Choose an existing resource folder.");
		}

		sources_.push_back({std::move(root), L"resources"});
	}
	Assets(Assets &&) = default;
	Assets(const Assets &) = delete;
	Assets &operator=(const Assets &) = delete;

	void AddSource(const fs::path &input, std::size_t index) {
		if (input.empty() || input.native().find(L'\0') != std::wstring::npos) {
			throw std::invalid_argument("Choose valid external asset folders.");
		}

		const auto directory = fs::canonical(PathUtils::ResolveFromExecutable(input));
		if (!fs::is_directory(directory)) {
			throw std::invalid_argument("An external asset source is not a folder.");
		}

		if (std::ranges::any_of(sources_, [&](const auto &source) {
			    return IsInside(source.directory, directory);
		    })) {
			return;
		}

		// 追加元どうしが重なる場合は、依存構成を保てる広いフォルダへまとめる。
		// 組み込み側の取得元は優先し、従来の出力パスを保つ。
		std::erase_if(sources_, [&](const auto &source) {
			return source.output != L"resources" && IsInside(directory, source.directory);
		});
		sources_.push_back({directory, fs::path(L"resources/external") /
		                                   std::to_wstring(index)});
	}

	fs::path AddModel(const fs::path &input) {
		const auto index = FindSource(input);
		const auto &[reference, entry] = AddFile(index, input);
		const auto &model = entry->second;

		if (const auto found = models_.find(model); found != models_.end()) {
			return found->second;
		}
		if (const auto failed = failedModels_.find(reference); failed != failedModels_.end()) {
			std::rethrow_exception(failed->second);
		}

		try {
			AddModelDependencies(index, model);
		} catch (const std::bad_alloc &) {
			throw;
		} catch (const std::exception &) {
			// 同じ検査中は診断を再利用し、参照元ごとの報告は呼び出し側で行う。
			failedModels_.emplace(reference, std::current_exception());
			throw;
		}

		models_.emplace(model, reference);
		return reference;
	}

	fs::path AddTexture(const fs::path &input,
	                    unsigned maximumDimension = 16384) {
		if (!PathUtils::IsImageFile(input))
			throw std::invalid_argument("Unsupported image texture extension.");
		const auto &[reference, entry] = AddFile(FindSource(input), input);
		const auto &file = entry->second;

		const auto validated = textures_.find(file);

		if (validated == textures_.end() ||
		    maximumDimension < validated->second) {
			try {
				ImageValidation::Read(file, maximumDimension);
				textures_.insert_or_assign(file, maximumDimension);
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &error) {
				throw std::runtime_error(
				    std::format("Could not export image \"{}\": {}",
				                PathUtils::ToUtf8(file), error.what()));
			}
		}

		return reference;
	}

	fs::path AddMaterial(const fs::path &input) {
		const auto &[reference, entry] = AddFile(FindSource(input), input);
		if (materialTexts_.contains(reference))
			return reference;
		MaterialAsset material;
		std::string error;
		const auto &file = entry->second;
		if (!MaterialSerializer::Load(file, material, error))
			throw std::runtime_error(error);
		if (const auto source = material.GetBaseColorTexturePath(file); !source.empty()) {
			const auto texture = AddTexture(source.lexically_normal());
			material.baseColorTexture = texture.lexically_relative(reference.parent_path());
		}
		std::string text;
		if (!MaterialSerializer::Serialize(material, text, error))
			throw std::runtime_error(error);
		materialTexts_.emplace(reference, std::move(text));
		return reference;
	}

	const auto &MaterialTexts() const { return materialTexts_; }

	fs::path AddFont(const fs::path &input) {
		const auto &reference = AddFile(FindSource(input), input).reference;
		if (!fonts_.contains(reference)) {
			TextRasterizer::ValidateFontAsset(input);
			fonts_.insert(reference);
		}
		return reference;
	}

	fs::path AddAudio(const fs::path &input, bool spatial) {
		if (!PathUtils::HasExtension(input, ".wav"))
			throw std::invalid_argument("Unsupported audio extension. Use WAV.");
		const auto &[reference, entry] = AddFile(FindSource(input), input);
		const auto &file = entry->second;
		auto found = audioChannels_.find(file);

		if (found == audioChannels_.end()) {
			WaveData wave;
			std::string error;
			if (!WaveReader::Load(file, wave, error))
				throw std::runtime_error(
				    std::format("Could not export audio \"{}\": {}",
				                PathUtils::ToUtf8(file), error));
			found = audioChannels_.emplace(file, wave.channels).first;
		}

		if (spatial && found->second != 1)
			throw std::runtime_error(
			    "Spatial Audio Source needs a mono WAV clip: " +
			    PathUtils::ToUtf8(file));
		return reference;
	}

	/// <summary>
	/// Luaを構文確認し、元のフォルダ構成を保って出力一覧へ登録する
	/// </summary>
	/// <param name="input">許可された取得元の絶対パス</param>
	/// <param name="invalidScript">構文検査に失敗した場合の編集先。不要ならnullptr</param>
	/// <returns>出力先基準のLuaアセット参照</returns>
	fs::path AddScript(const fs::path &input, fs::path *invalidScript = nullptr) {
		const auto &[reference, entry] = AddFile(FindSource(input), input);
		const auto &file = entry->second;

		if (!scripts_.contains(file)) {
			std::string source, error;
			if (!LuaScript::Read(file, source, error))
				throw std::runtime_error(error);
			auto scriptPath = file;
			scriptPath.make_preferred();
			LuaScriptProgram program;
			if (!LuaScript::Compile(source, PathUtils::ToUtf8(scriptPath), program,
			                        error)) {
				if (invalidScript)
					*invalidScript = std::move(scriptPath);
				throw std::runtime_error(error);
			}
			scripts_.insert(file);
		}

		return reference;
	}

	fs::path AddAnimationClip(const fs::path &input) {
		const auto &[reference, entry] = AddFile(FindSource(input), input);
		const auto &file = entry->second;
		if (!animationClips_.contains(file)) {
			AnimationClipComponent clip;
			std::string error;
			if (!AnimationClipAsset::Load(file, clip, error))
				throw std::runtime_error(error);
			animationClips_.insert(file);
		}
		return reference;
	}

	void ValidateScene(const fs::path &path) {
		const auto index = FindSource(path);
		ResourceFile(sources_[index].directory, path);
		sources_[index].used = true;
	}

	const auto &Files() const {
		return files_;
	}

	const auto &Sources() const {
		return sources_;
	}

  private:
	void AddModelDependencies(std::size_t index, const fs::path &model) {
		std::vector<ModelDependencyExportError::Failure> failures;
		std::set<fs::path> failedPaths;
		for (const auto &file : AssetDependencies::ModelFiles(model)) {
			try {
				AddFile(index, file);
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &error) {
				auto normalized = file.lexically_normal();
				if (failedPaths.insert(normalized).second) {
					auto reason = std::format("Could not include model dependency {}: {}",
					                          PathUtils::ToUtf8(normalized), error.what());
					failures.emplace_back(std::move(normalized), std::move(reason));
				}
			}
		}
		if (!failures.empty())
			throw ModelDependencyExportError(std::move(failures));
	}

	/// <summary>
	/// 参照先を許可された取得元へ対応付ける。リンクや実体の範囲はResourceFileで検証する
	/// </summary>
	/// <param name="path">素材の絶対パス</param>
	/// <returns>対応する取得元の添字。取得元外や無効な指定は例外</returns>
	std::size_t FindSource(const fs::path &path) const {
		if (!path.is_absolute() ||
		    path.native().find(L'\0') != std::wstring::npos) {
			throw std::invalid_argument("Use valid absolute asset references.");
		}

		const auto normalized = path.lexically_normal();
		const auto source = std::ranges::find_if(sources_, [&](const auto &candidate) {
			return IsInside(candidate.directory, normalized);
		});
		if (source != sources_.end())
			return static_cast<std::size_t>(source - sources_.begin());

		throw std::runtime_error(
		    "An asset is outside the configured resource folders: " +
		    PathUtils::ToUtf8(path));
	}

	/// <summary>
	/// 同じ取得元の構成を保持して通常ファイルを登録する。出力先の衝突は拒否する
	/// </summary>
	/// <param name="index">モデル本体と共通の取得元</param>
	/// <param name="path">依存ファイルの絶対パス</param>
	/// <returns>パッケージ基準の参照と登録済みの取得元</returns>
	const RegisteredFile &AddFile(std::size_t index, const fs::path &path) {
		// リンク検査を省略できるのは、同じ取得元と検査済みの生パスの組だけ。
		auto key = std::pair{index, path.native()};
		if (const auto found = registeredFiles_.find(key);
		    found != registeredFiles_.end()) {
			return found->second;
		}

		auto &source = sources_[index];
		const auto file = ResourceFile(source.directory, path);
		const auto relative =
		    source.output / PathUtils::RelativeInside(source.directory, file);
		const auto [found, inserted] = files_.try_emplace(relative, file);

		if (!inserted && found->second.native() != file.native() &&
		    !fs::equivalent(found->second, file)) {
			throw std::runtime_error("Asset output paths conflict: " +
			                         PathUtils::ToUtf8(relative));
		}

		source.used = true;
		return registeredFiles_.emplace(std::move(key), RegisteredFile{relative, found}).first->second;
	}

	std::vector<AssetSource> sources_;
	FileMap files_, models_;
	std::map<fs::path, std::string, PathLess> materialTexts_;
	std::map<fs::path, std::exception_ptr, PathLess> failedModels_;
	std::map<std::pair<std::size_t, fs::path::string_type>, RegisteredFile> registeredFiles_;
	std::map<fs::path, unsigned, PathLess> textures_;
	std::set<fs::path, PathLess> scripts_, fonts_;
	std::set<fs::path, PathLess> animationClips_;
	std::map<fs::path, std::uint16_t, PathLess> audioChannels_;
};

/// <summary>
/// 出力を作成する前に必要なファイルと相対パスの衝突を確認する
/// </summary>
class CopyPlan {
  public:
	explicit CopyPlan(fs::path destination)
	    : destination_(std::move(destination)) {
	}

	void Reserve(fs::path relative, const fs::path &source = {}) {
		relative = relative.lexically_normal().make_preferred();

		const auto found = files_.find(relative);

		if (found != files_.end()) {
			if (!source.empty() && !found->second.empty() &&
			    !PathLess{}(source, found->second) &&
			    !PathLess{}(found->second, source)) {
				return;
			}

			throw std::runtime_error("Output paths conflict: " +
			                         PathUtils::ToUtf8(relative));
		}

		if (directories_.contains(relative)) {
			throw std::runtime_error(
			    "An output file conflicts with a folder: " +
			    PathUtils::ToUtf8(relative));
		}

		for (auto parent = relative.parent_path(); !parent.empty();
		     parent = parent.parent_path()) {
			if (files_.contains(parent)) {
				throw std::runtime_error(
				    "An output folder conflicts with a file: " +
				    PathUtils::ToUtf8(parent));
			}

			directories_.insert(parent);
		}

		files_.emplace(relative, source);
	}

	void File(const fs::path &source, const fs::path &relative) {
		if (!fs::is_regular_file(source) ||
		    (GetFileAttributesW(source.c_str()) &
		     FILE_ATTRIBUTE_REPARSE_POINT)) {
			throw std::runtime_error(
			    "A required runtime file is missing or linked: " +
			    PathUtils::ToUtf8(source));
		}

		Reserve(relative, source);
	}

	void Tree(const fs::path &source, const fs::path &relative,
	          const fs::path &excludedDirectory = {}) {
		if (!fs::is_directory(source) || (GetFileAttributesW(source.c_str()) &
		                                  FILE_ATTRIBUTE_REPARSE_POINT)) {
			throw std::runtime_error(
			    "Required runtime resources are missing: " +
			    PathUtils::ToUtf8(source));
		}

		bool inside = false;

		try {
			PathUtils::RelativeInside(fs::canonical(source), destination_);
			inside = true;
		} catch (const std::runtime_error &) {
		}

		if (inside) {
			throw std::runtime_error(
			    "Output must be outside runtime resource and license folders.");
		}

		for (auto it = fs::recursive_directory_iterator(source);
		     it != fs::recursive_directory_iterator{}; ++it) {
			const auto &entry = *it;
			if (GetFileAttributesW(entry.path().c_str()) &
			    FILE_ATTRIBUTE_REPARSE_POINT) {
				throw std::runtime_error(
				    "Runtime resources cannot contain links.");
			}

			if (!excludedDirectory.empty() &&
			    !PathLess{}(entry.path(), excludedDirectory) &&
			    !PathLess{}(excludedDirectory, entry.path())) {
				it.disable_recursion_pending();
				continue;
			}

			if (entry.is_regular_file()) {
				Reserve(relative / entry.path().lexically_relative(source), entry.path());
			}
		}
	}

	const auto &Files() const {
		return files_;
	}

  private:
	fs::path destination_;
	std::map<fs::path, fs::path, PathLess> files_;
	std::set<fs::path, PathLess> directories_;
};

void ValidateDestinationPath(const fs::path &path) {
	if (path.empty() || path.native().find(L'\0') != std::wstring::npos ||
	    (path.has_root_path() && !path.is_absolute())) {
		throw std::runtime_error("Choose a new output folder.");
	}

	// Windowsの絶対パス変換で末尾のドットなどが取り除かれる前に検査する。
	const auto relative = path.relative_path();
	const auto invalid = std::find_if(relative.begin(), relative.end(), [](const auto &part) {
		return !part.empty() && part != L"." && part != L".." &&
		       !PathUtils::IsValidFileName(part);
	});
	if (invalid != relative.end()) {
		throw std::runtime_error("Invalid output folder name: " +
		                         PathUtils::ToUtf8(*invalid));
	}
}

/// <summary>
/// 既存の項目と重ならない出力先を取得する
/// </summary>
fs::path ResolveDestination(const fs::path &path, fs::path &existingParent) {
	ValidateDestinationPath(path);
	auto absolute = fs::absolute(path);
	// フォルダのパスを貼り付けたときに末尾の区切りがあっても同じ出力先として扱う。
	if (!absolute.has_filename() && absolute.has_relative_path()) {
		absolute = absolute.parent_path();
	}
	auto destination = fs::weakly_canonical(absolute);
	if (!destination.has_filename() && destination.has_relative_path()) {
		destination = destination.parent_path();
	}
	if (fs::exists(fs::symlink_status(absolute)) || fs::exists(destination)) {
		throw std::runtime_error(
		    "Output folder already exists. Choose a new folder.");
	}

	for (auto parent = destination.parent_path(); !parent.empty();) {
		if (fs::exists(parent)) {
			if (fs::is_directory(parent)) {
				existingParent = std::move(parent);
				return destination;
			}
			throw OutputFileError("An output parent is a file: " +
			                          PathUtils::ToUtf8(parent),
			                      parent, false);
		}
		auto next = parent.parent_path();
		if (next == parent) {
			break;
		}
		parent = std::move(next);
	}
	throw std::runtime_error("The output folder has no accessible parent folder.");
}

void ValidateExportedMesh(const SceneObject &object, const fs::path &destination,
                          Assets &exportedAssets) {
	if (object.meshRenderer) {
		for (const auto &[slot, path] : object.meshRenderer->materials.slots)
			exportedAssets.AddMaterial(destination / path);
		for (const auto &[slot, path] :
		     object.meshRenderer->textures.slots) {
			exportedAssets.AddTexture(destination / path);
		}
	}

	if (object.HasMesh()) {
		exportedAssets.AddModel(destination /
		                        object.mesh->modelPath);
	}
}

void ValidateExportedAssets(const std::vector<SceneDependencyGraph::Entry> &graph,
                            const fs::path &destination) {
	Assets exportedAssets(fs::canonical(destination / L"resources"));

	for (const auto &entry : graph)
		for (const auto &[id, object] : entry.objects) {
			if (object.text && !object.text->fontAsset.empty())
				exportedAssets.AddFont(destination / object.text->fontAsset);
			if (object.image && !object.image->texture.empty())
				exportedAssets.AddTexture(
				    destination / object.image->texture, kImageAndParticleTextureLimit);
			if (object.particleEmitter &&
			    !object.particleEmitter->texture.empty())
				exportedAssets.AddTexture(
				    destination / object.particleEmitter->texture, kImageAndParticleTextureLimit);
			if (object.animationClip && object.animationClip->usesAsset)
				exportedAssets.AddAnimationClip(destination / object.animationClip->asset);
			if (object.script && !object.script->asset.empty())
				exportedAssets.AddScript(destination /
				                         object.script->asset);
			if (object.audioSource && !object.audioSource->clipPath.empty())
				exportedAssets.AddAudio(destination /
				                            object.audioSource->clipPath,
				                        object.audioSource->spatial);
			ValidateExportedMesh(object, destination, exportedAssets);
		}
}

fs::path FindScriptDiagnosticAsset(const Scene &scene, SceneObjectId id,
                                    std::string_view message) {
	const auto script = SceneScripts::FindFailedScript(scene, id, message);
	if (script.empty())
		return {};

	const auto path = PathUtils::ResolveFromExecutable(script);
	std::error_code status;
	return fs::is_regular_file(path, status) ? path : fs::path{};
}

fs::path FindClipDiagnosticAsset(const Scene &scene, const CameraPose &fallback,
                                 SceneObjectId id, std::string_view message) {
	const auto *object = scene.FindObject(id);
	if (!object || !object->animationClip || !object->animationClip->usesAsset)
		return {};

	// 再生用のクリップを展開する前の検査から、同じ指摘の編集元を取得する。
	const auto diagnostics = SceneValidation::Inspect(scene, fallback, false);
	const auto match = std::ranges::find_if(diagnostics, [&](const auto &diagnostic) {
		return diagnostic.objectId == id && diagnostic.message == message &&
		       !diagnostic.assetPath.empty();
	});
	return match == diagnostics.end() ? fs::path{}
	                                  : PathUtils::ResolveFromExecutable(match->assetPath);
}

bool ValidateExportSimulation(const Scene &scene, const GameConfig &config,
                              bool startup, std::string &error, SceneObjectId &id) {
	if (!startup)
		return SceneSimulation::Validate(scene, error, config.fallbackCamera, id);

	SceneSimulation simulation;
	simulation.SetRigidBodyGravity(config.rigidBodyGravity);
	return simulation.Start(scene, error, config.fallbackCamera, &id);
}

template<class ReportIssue>
bool ValidateExportConfig(const GameConfig &config, const ReportIssue &reportIssue) {
	if (!config.HasValidWindowTitle()) {
		reportIssue("Enter a valid game title.");
	}
	if (!GameConfig::IsValidWindowDimension(config.width)) {
		reportIssue("Window width must be between 1 and 8192.");
	}
	if (!GameConfig::IsValidWindowDimension(config.height)) {
		reportIssue("Window height must be between 1 and 8192.");
	}
	const bool startupSettingsValid = config.HasValidStartupSettings();
	if (!startupSettingsValid) {
		reportIssue("Game startup settings are invalid. Check Game Settings.");
	} else {
		try {
			PathUtils::RelativeInside(fs::path(L"resources"),
			                          config.scenePath.lexically_normal());
		} catch (const std::runtime_error &issue) {
			reportIssue(issue.what());
		}
	}
	return startupSettingsValid;
}

template<class AppendIssue>
void CheckExportDestination(const GameExportOptions &options, fs::path &destination,
                            fs::path &existingOutputParent, const AppendIssue &appendIssue) {
	try {
		destination = ResolveDestination(options.destination, existingOutputParent);
	} catch (const OutputFileError &issue) {
		appendIssue(issue.what(), {}, 0, {}, {}, issue.GetPath(),
		            GameExportField::OUTPUT_FOLDER);
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const std::exception &issue) {
		const auto &path = options.destination;
		const auto location =
		    path.is_absolute() && path.native().find(L'\0') == std::wstring::npos
		        ? path : fs::path{};
		appendIssue(issue.what(), {}, 0, {}, {}, location, GameExportField::OUTPUT_FOLDER);
	}
}

bool IsValidExportDirectoryPath(const fs::path &path) {
	return !path.empty() && path.native().find(L'\0') == std::wstring::npos &&
	       (!path.has_root_path() || path.is_absolute());
}

template<class AppendIssue>
fs::path CheckExportRuntime(const GameExportOptions &options, const AppendIssue &appendIssue) {
	fs::path runtimeRoot;
	fs::path runtimeLocation;
	try {
		if (!IsValidExportDirectoryPath(options.runtimeDirectory)) {
			throw std::invalid_argument("Choose a valid Runtime folder.");
		}
		std::error_code runtimeError;
		runtimeLocation = fs::absolute(options.runtimeDirectory, runtimeError);
		runtimeRoot = fs::canonical(options.runtimeDirectory, runtimeError);
		if (runtimeError || !fs::is_directory(runtimeRoot, runtimeError)) {
			throw std::runtime_error(
			    "Release Runtime output folder is unavailable. Build Release "
			    "Runtime before exporting.");
		}
		runtimeLocation = runtimeRoot / L"Runtime.build.json";
		ValidateRuntimeBuild(runtimeRoot);
		runtimeLocation = runtimeRoot;
		const auto checkRuntimeFile = [&](const fs::path &path) {
			std::error_code status;
			if (!fs::is_regular_file(path, status) ||
			    (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) {
				appendIssue("A required Runtime file is missing, inaccessible, or linked: " +
				                PathUtils::ToUtf8(path) + "\nRebuild Release Runtime.",
				            {}, 0, {}, {}, path);
			}
		};
		checkRuntimeFile(runtimeRoot / L"Runtime.exe");
		for (const auto *name : kRuntimeBinaries)
			checkRuntimeFile(runtimeRoot / name);
		for (const auto *shader : kRuntimeShaders)
			checkRuntimeFile(runtimeRoot / L"resources/engine" / shader);
		for (const auto *font : {L"MPLUS1p-Regular.ttf", L"MPLUS1p-Bold.ttf"})
			checkRuntimeFile(runtimeRoot / L"resources/engine/fonts" / font);
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const std::exception &issue) {
		appendIssue(issue.what(), {}, 0, {}, {}, runtimeLocation);
	}
	return runtimeRoot;
}

template<class ReportObjectIssue, class ResolveReference>
auto ReadExportGraph(const Scene &scene, const GameExportOptions &options,
                     const ResolveReference &resolveReference,
                     const ReportObjectIssue &reportObjectIssue,
                     bool &startupIsTarget, bool &incompleteGraph) {
	auto graph = SceneDependencyGraph::Read(
	    {.source = options.startupScenePath,
	     .objects = scene.GetObjects(),
	     .lighting = scene.GetLighting()},
	    [&](const auto &path) {
		    const auto absolute = resolveReference(path);
		    auto resolved = ResourceFile(fs::canonical(absolute.parent_path()),
		                                 absolute);
		    if (!startupIsTarget && !options.startupScenePath.empty()) {
			    startupIsTarget =
			        PathUtils::IsSameFile(resolved, options.startupScenePath);
		    }
		    return resolved;
	    },
	    [&](const auto &path, Scene &loaded) {
		    std::string loadError;
		    if (!SceneSerializer::Load(loaded, path, &loadError))
			    throw std::runtime_error(
			        "Could not read destination scene: " +
			        PathUtils::ToUtf8(path) + "\n" + loadError);
	    },
	    [&](const auto &path, Scene &loaded, SceneObjectId &counter) {
		    std::string issue;
		    if (!PrefabSerializer::Load(path, loaded, issue, &counter))
			    throw std::runtime_error(issue);
	    },
	    [&](std::string issue, const auto &entry, SceneObjectId id,
	        const fs::path &path) {
		    incompleteGraph = true;
		    fs::path target;
		    try {
			    target = resolveReference(path);
		    } catch (const std::bad_alloc &) {
			    throw;
		    } catch (const std::exception &) {
			    // 解決できない参照は、参照元への移動だけを提供する。
		    }
		    reportObjectIssue(std::move(issue), entry, id, {}, target);
	    });
	return graph;
}

template<class AppendIssue>
Assets CollectExportAssetSources(const GameExportOptions &options, const fs::path &resourceRoot,
                                 const std::vector<SceneDependencyGraph::Entry> &graph,
                                 const AppendIssue &appendIssue) {
	auto sourceDirectories = options.assetDirectories;
	for (std::size_t i = 1; i < graph.size(); ++i)
		sourceDirectories.push_back(graph[i].source.parent_path());
	Assets assets(resourceRoot);
	for (std::size_t i = 0; i < sourceDirectories.size(); ++i) {
		const auto &path = sourceDirectories[i];
		try {
			assets.AddSource(path, i);
		} catch (const std::bad_alloc &) {
			throw;
		} catch (const std::exception &issue) {
			const auto location = IsValidExportDirectoryPath(path) ? path : fs::path{};
			appendIssue("Could not use external asset folder: " + PathUtils::ToUtf8(location) +
			                "\n" + issue.what(), {}, 0, {}, {}, location);
		}
	}
	return assets;
}

template<class ReportObjectIssue>
std::vector<fs::path> PlanExportScenePaths(
    GameConfig &config, bool startupIsTarget,
    const std::vector<SceneDependencyGraph::Entry> &graph, Assets &assets,
    const ReportObjectIssue &reportObjectIssue) {
	// Luaの遷移先として参照できる名前で、起動シーンも出力する。
	if (startupIsTarget &&
	    !PathUtils::HasExtension(config.scenePath.stem(), ".scene")) {
		config.scenePath.replace_extension(L".scene.json");
	}
	std::vector<fs::path> scenePaths{config.scenePath};

	for (std::size_t i = 1; i < graph.size(); ++i) {
		const auto &entry = graph[i];
		try {
			assets.ValidateScene(entry.source);
		} catch (const std::bad_alloc &) {
			throw;
		} catch (const std::exception &issue) {
			reportObjectIssue("Could not use scene dependency: " + PathUtils::ToUtf8(entry.source) +
			                      "\n" + issue.what(), entry, 0);
		}
		if (entry.prefab)
			scenePaths.push_back(fs::path(L"resources/prefabs") /
			                     std::format("Prefab{}.prefab.json", i));
		else
			scenePaths.push_back(fs::path(L"resources/scenes/transitions") /
			                     std::format("Scene{}.scene.json", i));
	}
	return scenePaths;
}

template<class AppendIssue>
void CheckExportPathOverlap(const fs::path &destination, const fs::path &runtimeRoot,
                            const Assets &assets, const AppendIssue &appendIssue) {
	if (!destination.empty()) {
		const auto reportOverlap = [&](const fs::path &source) {
			if (!IsInside(source, destination)) {
				return false;
			}
			appendIssue(
			    "Output must be outside all resource and asset folders: " +
			        PathUtils::ToUtf8(source),
			    {}, 0, {}, {}, destination, GameExportField::OUTPUT_FOLDER);
			return true;
		};
		if (std::ranges::none_of(assets.Sources(), [&](const auto &source) {
			    return reportOverlap(source.directory);
		    }) && !runtimeRoot.empty()) {
			for (const auto *relative : {L"resources/engine", L"licenses"}) {
				std::error_code status;
				const auto source = fs::canonical(runtimeRoot / relative, status);
				if (!status && reportOverlap(source)) {
					break;
				}
			}
		}
	}
}

template<class FindDestination, class CheckArrival, class AppendIssue>
void ValidateEntryArrivals(const SceneDependencyGraph::Entry &entry, const std::vector<SceneDependencyGraph::Entry> &graph,
                           bool incompleteGraph,
                           const FindDestination &findDestination, const CheckArrival &checkArrival,
                           const AppendIssue &appendIssue) {
	for (const auto &[id, object] : entry.objects) {
		if (!object.triggerActions)
			continue;
		const auto &actions = object.triggerActions->actions;
		for (std::size_t actionIndex = 0; actionIndex < actions.size(); ++actionIndex) {
			const auto &action = actions[actionIndex];
			if (action.operation !=
			        TriggerAction::Operation::LOAD_SCENE ||
			    action.scenePath.empty() || action.arrivalTag.empty())
				continue;
			const auto found = findDestination(action.scenePath, false);
			if (found == graph.end()) {
				// 読み込めなかった遷移先は依存関係の検査で報告済み。
				if (incompleteGraph)
					continue;
				throw std::runtime_error(
				    "Tagged arrival requires a destination scene in "
				    "the export graph.");
			}
			const auto index =
			    static_cast<std::size_t>(found - graph.begin());
			const auto &arrival = checkArrival(index, action.arrivalTag);
			if (!arrival.error.empty())
				appendIssue(
				    std::format("{} / {} (ID {}), Trigger Actions > Action {}: "
				                "Load Scene to '{}' (Arrival Tag '{}'): {}",
				                entry.source.empty() ? "Untitled scene"
				                                     : PathUtils::ToUtf8(entry.source),
				                object.name.empty() ? "Object" : object.name, id,
				                actionIndex + 1, PathUtils::ToUtf8(found->source),
				                action.arrivalTag, arrival.error),
				    found->source, arrival.invalidObject, {}, {},
				    entry.prefab ? entry.source : fs::path{},
				    GameExportField::NONE,
				    entry.prefab ? fs::path{} : entry.source,
				    entry.prefab ? 0 : id);
		}
	}
}

template<class FindDestination, class AppendIssue>
void ValidateExportArrivals(const std::vector<SceneDependencyGraph::Entry> &graph,
                            const GameConfig &config, bool startupSettingsValid,
                            bool incompleteGraph, const FindDestination &findDestination,
                            const AppendIssue &appendIssue) {
	if (!startupSettingsValid) {
		return;
	}

	// アセット参照を出力先へ書き換える前に、遷移先の到着地点を検証する。
	struct ArrivalCheck {
		std::string error;
		SceneObjectId invalidObject = 0;
	};
	std::map<std::pair<std::size_t, std::string>, ArrivalCheck> checkedArrivals;
	const auto checkArrival = [&](std::size_t index, const std::string &tag)
	    -> const ArrivalCheck & {
		auto [check, inserted] = checkedArrivals.try_emplace({index, tag});
		auto &arrival = check->second;
		if (inserted) {
			Scene candidate;
			candidate.ReplaceObjects(graph[index].objects);
			SceneSimulation::ValidateArrival(
			    std::move(candidate), tag, arrival.error,
			    config.fallbackCamera, arrival.invalidObject);
		}
		return arrival;
	};

	for (const auto &entry : graph) {
		ValidateEntryArrivals(entry, graph, incompleteGraph,
		                      findDestination, checkArrival, appendIssue);
	}
}

template<class DestinationReference>
void RewriteExportSceneLinks(SceneObject &object, bool incompleteGraph,
                             const DestinationReference &destinationReference) {
	object.prefabLink.reset();
	if (!incompleteGraph && object.triggerActions)
		for (auto &action : object.triggerActions->actions) {
			if (action.operation !=
			        TriggerAction::Operation::LOAD_SCENE ||
			    action.scenePath.empty())
				continue;
			action.scenePath = destinationReference(
			    action.scenePath, std::nullopt,
			    "Destination scene is not in the export graph.");
		}
	if (!incompleteGraph && object.script)
		for (auto *bindings :
		     {&object.script->prefabs, &object.script->scenes})
			for (auto &[name, path] : *bindings) {
				(void)name;

				if (path.empty())
					continue;
				path = destinationReference(
				    path, PrefabSerializer::IsPrefabPath(path),
				    "Script Scene or Prefab is not in the export graph.");
			}
}

template<class Add, class ResolveReference, class Report>
void IncludeExportAsset(fs::path &path, const Add &add,
                        const ResolveReference &resolveReference, const Report &report) {
	fs::path input;
	try {
		input = resolveReference(path);
		path = add(input);
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const AssetDependencies::MissingModelDependencies &error) {
		for (const auto &file : error.paths)
			report(AssetDependencies::DescribeMissingModelDependency(file), file);
	} catch (const ModelDependencyExportError &error) {
		for (const auto &[file, reason] : error.failures)
			report(reason, file);
	} catch (const std::exception &error) {
		report(error.what(), input);
	}
}

template<class Describe, class ReportObjectIssue>
void ValidateExportScene(const SceneDependencyGraph::Entry &entry, const GameConfig &config,
                         bool isStartup, bool canCheckSimulation, const Describe &describe,
                         const ReportObjectIssue &reportObjectIssue) {
	const auto inputIssues = SceneValidation::InspectInputs(
	    entry.objects, config.actions);
	for (const auto &inputIssue : inputIssues) {
		reportObjectIssue(
		    describe(inputIssue.objectId) + "\n" + inputIssue.message,
		    entry, inputIssue.objectId);
	}
	std::string issue;
	SceneObjectId invalidObject = 0;
	Scene candidate;
	const auto validateSimulation = [&] {
		candidate.ReplaceObjects(entry.objects);
		return ValidateExportSimulation(candidate, config,
		                                isStartup, issue, invalidObject);
	};
	if (canCheckSimulation && !validateSimulation()) {
		const auto scriptPath = FindScriptDiagnosticAsset(candidate, invalidObject, issue);
		const auto assetPath = scriptPath.empty()
		    ? FindClipDiagnosticAsset(candidate, config.fallbackCamera,
		                              invalidObject, issue)
		    : fs::path{};
		reportObjectIssue(describe(invalidObject) + "\n" + issue, entry,
		                  invalidObject, scriptPath, assetPath);
	}
}

template<class IncludeAsset>
void IncludeExportVisualAssets(SceneObject &object, Assets &assets, const IncludeAsset &includeAsset) {
	const auto addUITexture = [&](const fs::path &path) {
		return assets.AddTexture(path, kImageAndParticleTextureLimit);
	};

	if (object.text && !object.text->fontAsset.empty())
		includeAsset(object.text->fontAsset, "Text Font",
		             [&](const auto &path) { return assets.AddFont(path); });
	if (object.image && !object.image->texture.empty())
		includeAsset(object.image->texture, "Image", addUITexture);
	if (object.particleEmitter &&
	    !object.particleEmitter->texture.empty())
		includeAsset(object.particleEmitter->texture, "Particle texture",
		             addUITexture);
}

template<class IncludeAsset, class Objects>
void IncludeExportBehaviorAssets(
    SceneObject &object, Assets &assets, const Objects &objects,
    bool canCheckSimulation, const IncludeAsset &includeAsset) {
	if (object.animationClip && object.animationClip->usesAsset)
		includeAsset(object.animationClip->asset, "Animation Clip",
		             [&](const auto &path) {
			             auto reference = assets.AddAnimationClip(path);
			             if (!canCheckSimulation)
				             CheckAnimationBindings(*object.animationClip, path, objects);
			             return reference;
		             });
	if (object.script && !object.script->asset.empty()) {
		fs::path failedScript;
		includeAsset(object.script->asset, "Lua Script",
		             [&](const auto &path) {
			             return assets.AddScript(path, &failedScript);
		             },
		             failedScript);
	}
	if (object.audioSource && !object.audioSource->clipPath.empty())
		includeAsset(object.audioSource->clipPath, "Audio Source",
		             [&](const auto &path) {
			             return assets.AddAudio(
			                 path, object.audioSource->spatial);
		             });
}

template<class IncludeAsset>
void IncludeExportMeshAssets(SceneObject &object, Assets &assets, const IncludeAsset &includeAsset) {
	if (object.meshRenderer) {
		for (auto &[slot, path] : object.meshRenderer->materials.slots)
			includeAsset(path, "Material asset",
			             [&](const auto &input) { return assets.AddMaterial(input); });
		for (auto &[slot, path] : object.meshRenderer->textures.slots)
			includeAsset(path, "Material texture",
			             [&](const auto &input) {
				             return assets.AddTexture(input);
			             });

	}

	if (object.HasMesh())
		includeAsset(object.mesh->modelPath, "Mesh",
		             [&](const auto &path) { return assets.AddModel(path); });
}

template<class ReportObjectIssue, class ResolveReference, class DestinationReference>
void PrepareExportScenes(std::vector<SceneDependencyGraph::Entry> &graph,
                         const GameConfig &config, bool startupSettingsValid, bool incompleteGraph,
                         Assets &assets, const ReportObjectIssue &reportObjectIssue,
                         const ResolveReference &resolveReference,
                         const DestinationReference &destinationReference) {
	for (auto &entry : graph) {
		const auto describe = [&](SceneObjectId id) {
			const auto sceneLabel = entry.source.empty()
			                            ? "Startup scene"
			                            : PathUtils::ToUtf8(entry.source);
			const auto found = entry.objects.find(id);
			return found == entry.objects.end()
			           ? sceneLabel
			           : std::format("{} / {} (ID {})", sceneLabel,
			                         found->second.name, id);
		};
		// 参照先が欠けている場合も、読めたシーンの入力設定と素材を検査する。
		const bool canCheckSimulation =
		    startupSettingsValid && !incompleteGraph && !entry.prefab;
		ValidateExportScene(entry, config, &entry == &graph.front(), canCheckSimulation,
		                    describe, reportObjectIssue);
		auto &objects = entry.objects;

		for (auto &[id, object] : objects) {
			RewriteExportSceneLinks(object, incompleteGraph, destinationReference);

			const auto includeAsset = [&](fs::path &path, const char *kind,
			                              const auto &add,
			                              const fs::path &failedScript = {}) {
				const auto report = [&](std::string_view reason, const fs::path &location) {
					reportObjectIssue(std::format(
					    "{} / {}: {}\n{}", describe(id), kind, PathUtils::ToUtf8(path),
					    reason), entry, id, failedScript, location);
				};
				IncludeExportAsset(path, add, resolveReference, report);
			};
			IncludeExportVisualAssets(object, assets, includeAsset);
			IncludeExportBehaviorAssets(object, assets, objects, canCheckSimulation, includeAsset);
			IncludeExportMeshAssets(object, assets, includeAsset);
		}
	}
}

void AddOptionalRuntimeLibraries(CopyPlan &plan, const fs::path &runtimeRoot) {
	for (const auto &entry : fs::directory_iterator(runtimeRoot)) {
		const auto filename = entry.path().filename();
		const auto &name = filename.native();
		if (!(name.starts_with(L"msvcp140") || name.starts_with(L"vcruntime140") ||
		      name == L"concrt140.dll" || name == L"vccorlib140.dll") ||
		    !PathUtils::HasExtension(filename, ".dll")) {
			continue;
		}
		if (std::ranges::any_of(kRuntimeBinaries, [&](const wchar_t *required) {
			    return name == required;
		    })) {
			continue;
		}

		plan.File(entry.path(), filename);
	}
}

CopyPlan PlanExportCopies(const fs::path &destination, const fs::path &runtimeRoot,
                          const std::vector<fs::path> &scenePaths, const Assets &assets) {
	CopyPlan plan(destination);
	for (const auto &path : scenePaths)
		plan.Reserve(path);
	plan.Reserve(L"game.json");
	const auto runtimeExecutable = runtimeRoot / L"Runtime.exe";
	const fs::path gameExecutable = L"Game.exe";
	plan.File(runtimeExecutable, gameExecutable);

	for (const auto *name : kRuntimeBinaries) {
		plan.File(runtimeRoot / name, name);
	}

	AddOptionalRuntimeLibraries(plan, runtimeRoot);

	const auto engineResources = runtimeRoot / L"resources" / L"engine";
	plan.Tree(engineResources, L"resources/engine",
	          engineResources / L"shaders" / L"debug");
	plan.Tree(runtimeRoot / L"licenses", L"licenses");

	for (const auto &[relative, file] : assets.Files()) {
		if (assets.MaterialTexts().contains(relative))
			plan.Reserve(relative);
		else
			plan.File(file, relative);
	}

	for (const auto &source : assets.Sources()) {
		// 従来のライセンス配置を保ち、未使用の追加フォルダからはコピーしない。
		if (!source.used && source.output != L"resources") {
			continue;
		}

		const auto licenses = source.directory / L"licenses";

		if (fs::is_directory(licenses)) {
			plan.Tree(licenses,
			          fs::path(L"licenses/assets") /
			              source.output.lexically_relative(L"resources"));
		}
	}
	return plan;
}

struct ExportText {
	std::string config;
	std::vector<std::pair<fs::path, std::string>> scenes;
	std::uintmax_t sceneBytes = 0;
};

ExportText SerializeExportText(
    const std::vector<SceneDependencyGraph::Entry> &graph, const GameConfig &config,
    const std::vector<fs::path> &scenePaths, const fs::path &destination, bool writeOutput) {
	std::string problem;
	std::string configText;
	std::vector<std::pair<fs::path, std::string>> sceneFiles;
	if (writeOutput) {
		sceneFiles.reserve(graph.size());
	}
	std::uintmax_t sceneTextBytes = 0;

	for (std::size_t i = 0; i < graph.size(); ++i) {
		const auto &entry = graph[i];
		const auto &relative = scenePaths[i];
		Scene snapshot;
		entry.RestoreScene(snapshot);
		std::string text;

		if (entry.prefab) {
			SceneAssetReferences::Rewrite(snapshot, [&](const auto &path) {
				return path.is_absolute() ? path : destination / path;
			});
			if (!PrefabSerializer::Serialize(
			        snapshot, std::nullopt, destination / relative, text,
			        problem, entry.nextSourceId))
				throw std::runtime_error(problem);
		} else {
			if (!SceneSerializer::Serialize(snapshot, text))
				throw std::runtime_error("Could not serialize an exported scene.");
		}
		sceneTextBytes += text.size();
		if (writeOutput) {
			sceneFiles.emplace_back(relative, std::move(text));
		}
	}

	if (!config.Serialize(configText, problem)) {
		throw std::runtime_error(problem);
	}
	GUID exportId{};
	if (writeOutput && FAILED(CoCreateGuid(&exportId))) {
		throw std::runtime_error("Could not create the export identifier.");
	}
	// 検査でも同じ文字数を計上する。識別子に制作環境のパスは含めない。
	const auto packageId = std::format("{:08x}{:04x}{:04x}{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
	                            exportId.Data1, exportId.Data2, exportId.Data3,
	                            exportId.Data4[0], exportId.Data4[1], exportId.Data4[2], exportId.Data4[3],
	                            exportId.Data4[4], exportId.Data4[5], exportId.Data4[6], exportId.Data4[7]);
	auto configJson = nlohmann::json::parse(configText);
	configJson["exportId"] = packageId;
	// 現行の形式バージョンに対応する Runtime はセーブなしの試遊に対応している。
	configJson["supportsFreshStart"] = true;
	configText = configJson.dump(2) + '\n';
	return {std::move(configText), std::move(sceneFiles), sceneTextBytes};
}

template<class AppendIssue>
GameExporter::CheckSummary MeasureExport(const CopyPlan &plan, const Assets &assets,
                                         const ExportText &outputText,
                                         const AppendIssue &appendIssue) {
	GameExporter::CheckSummary result;
	const auto &plannedFiles = plan.Files();
	result.contentBytes = outputText.config.size() + outputText.sceneBytes;
	for (const auto &[relative, text] : assets.MaterialTexts())
		result.contentBytes += text.size();
	// コピー元のない項目は生成するファイルで、その容量は計上済み。
	for (const auto &[relative, source] : plannedFiles) {
		if (source.empty())
			continue;
		try {
			result.contentBytes += OutputDirectory::GetSourceSize(source);
		} catch (const OutputFileError &issue) {
			appendIssue(issue.what(), {}, 0, {}, {}, issue.GetPath());
		}
	}
	return result;
}

template<class AppendIssue>
bool CheckExportSpace(const fs::path &existingOutputParent, const fs::path &destination,
                      std::uintmax_t contentBytes, const AppendIssue &appendIssue) {
	std::error_code spaceError;
	const auto space = fs::space(existingOutputParent, spaceError);
	const bool availableSpaceKnown =
	    !spaceError && space.available != static_cast<std::uintmax_t>(-1);
	if (availableSpaceKnown && space.available < contentBytes) {
		appendIssue(std::format(
		                "Not enough space for export: {} bytes needed, {} bytes available.",
		                contentBytes, space.available),
		            {}, 0, {}, {}, destination, GameExportField::OUTPUT_FOLDER);
		return false;
	}
	return true;
}

void FinishExportCheck(GameExporter::CheckSummary &result, const CopyPlan &plan,
                       const std::vector<SceneDependencyGraph::Entry> &graph,
                       GameExporter::CheckSummary *summary) {
	if (summary) {
		for (const auto &entry : graph) {
			if (!entry.prefab) {
				result.includedScenes.push_back(entry.source);
			}
		}
		result.fileCount = plan.Files().size();
		*summary = std::move(result);
	}
}

void WriteExportFiles(OutputDirectory &output, const CopyPlan &plan, const Assets &assets,
                      const std::vector<SceneDependencyGraph::Entry> &graph,
                      const ExportText &outputText, const fs::path &runtimeRoot,
                      const fs::path &destination) {
	const fs::path gameExecutable = L"Game.exe";
	// 起動用の実行ファイルは、素材の検証と設定の書き込みが済んでからコピーする。
	for (const auto &[relative, source] : plan.Files()) {
		if (!source.empty() && relative != gameExecutable) {
			output.Copy(source, relative);
		}
	}

	for (const auto &[relative, text] : assets.MaterialTexts())
		output.Text(relative, text);

	ValidateExportedAssets(graph, destination);

	for (const auto &[relative, text] : outputText.scenes)
		output.Text(relative, text);
	output.Text(L"game.json", outputText.config);
	output.Copy(runtimeRoot / L"Runtime.exe", gameExecutable);
}

std::vector<GameExporter::SceneSource> ExportSceneSources(
    const std::vector<SceneDependencyGraph::Entry> &graph,
    const std::vector<fs::path> &scenePaths) {
	std::vector<GameExporter::SceneSource> sources;
	for (std::size_t i = 0; i < scenePaths.size(); ++i) {
		if (!graph[i].prefab && !graph[i].source.empty()) {
			sources.push_back({scenePaths[i], graph[i].source});
		}
	}
	return sources;
}

template<class ReportObjectIssue, class ResolveReference, class AppendIssue>
void ValidateAndPrepareExportScenes(
    std::vector<SceneDependencyGraph::Entry> &graph, const GameConfig &config,
    const std::vector<fs::path> &scenePaths, bool startupSettingsValid, bool incompleteGraph,
    Assets &assets, const ReportObjectIssue &reportObjectIssue,
    const ResolveReference &resolveReference, const AppendIssue &appendIssue) {
	std::map<std::pair<fs::path, std::optional<bool>>, decltype(graph.begin())> destinations;
	const auto findDestination = [&](const fs::path &path, std::optional<bool> prefab) {
		auto [cached, inserted] = destinations.try_emplace({path, prefab}, graph.end());
		if (inserted) {
			cached->second = std::ranges::find_if(graph, [&](const auto &target) {
				return (!prefab || target.prefab == *prefab) &&
				       !target.source.empty() &&
				       PathUtils::IsSameFile(target.source, path);
			});
		}
		return cached->second;
	};
	const auto destinationReference = [&](const fs::path &path,
	                                      std::optional<bool> prefab,
	                                      const char *missing) -> const fs::path & {
		const auto found = findDestination(path, prefab);
		if (found == graph.end())
			throw std::runtime_error(missing);
		return scenePaths[static_cast<std::size_t>(found - graph.begin())];
	};

	ValidateExportArrivals(graph, config, startupSettingsValid, incompleteGraph,
	                       findDestination, appendIssue);

	PrepareExportScenes(graph, config, startupSettingsValid, incompleteGraph, assets,
	                    reportObjectIssue, resolveReference, destinationReference);
}

template<class AppendIssue>
bool CreateExportOutput(OutputDirectory &output, const fs::path &destination,
                        const AppendIssue &appendIssue) {
	try {
		output.Create(destination);
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const std::exception &issue) {
		appendIssue(std::string(issue.what()) + output.Cleanup(), {}, 0, {}, {},
		            destination, GameExportField::OUTPUT_FOLDER);
		return false;
	}
	return true;
}

struct PreparedExportScenes {
	std::vector<SceneDependencyGraph::Entry> graph;
	Assets assets;
	GameConfig config;
	std::vector<fs::path> paths;
};

template<class AppendIssue>
PreparedExportScenes PrepareGameExportScenes(
    const Scene &scene, const GameExportOptions &options, const fs::path &destination,
    const fs::path &runtimeRoot, bool startupSettingsValid, const AppendIssue &appendIssue) {
	if (!IsValidExportDirectoryPath(options.resourceDirectory)) {
		throw std::invalid_argument("Choose a valid resource folder.");
	}
	const auto resourceRoot = fs::canonical(options.resourceDirectory);

	const auto reportObjectIssue = [&](std::string issue, const auto &entry,
	                                   SceneObjectId id,
	                                   const fs::path &scriptPath = {},
	                                   const fs::path &assetPath = {}) {
		appendIssue(std::move(issue), entry.prefab ? fs::path{} : entry.source,
		            entry.prefab || !entry.objects.contains(id) ? 0 : id,
		            scriptPath, assetPath, entry.prefab ? entry.source : fs::path{});
	};

	const auto resolveReference = [&](const fs::path &path) {
		return path.is_absolute()
		           ? path
		           : resourceRoot / PathUtils::RelativeInside(
		                                fs::path(L"resources"),
		                                path.lexically_normal());
	};
	bool startupIsTarget = false;
	bool incompleteGraph = false;
	auto graph = ReadExportGraph(scene, options, resolveReference, reportObjectIssue,
	                             startupIsTarget, incompleteGraph);

	auto assets = CollectExportAssetSources(options, resourceRoot, graph, appendIssue);

	auto config = options.config;
	auto scenePaths = PlanExportScenePaths(config, startupIsTarget, graph, assets,
	                                            reportObjectIssue);

	CheckExportPathOverlap(destination, runtimeRoot, assets, appendIssue);

	ValidateAndPrepareExportScenes(graph, options.config, scenePaths, startupSettingsValid,
	                              incompleteGraph, assets, reportObjectIssue,
	                              resolveReference, appendIssue);
	return {std::move(graph), std::move(assets), std::move(config), std::move(scenePaths)};
}

void CompleteGameExport(
    OutputDirectory &output, fs::path &destination, fs::path *writtenDirectory,
    const std::vector<SceneDependencyGraph::Entry> &graph, const std::vector<fs::path> &scenePaths,
    std::vector<GameExporter::SceneSource> *sceneSources) {
	auto sources = sceneSources ? ExportSceneSources(graph, scenePaths)
	                            : std::vector<GameExporter::SceneSource>{};

	output.Complete();
	if (writtenDirectory) {
		*writtenDirectory = std::move(destination);
	}
	if (sceneSources) {
		*sceneSources = std::move(sources);
	}
}

bool ProcessExport(const Scene &scene, const GameExportOptions &options,
                   std::string &error, bool writeOutput,
                   std::vector<GameExportIssue> *issues,
                   GameExporter::CheckSummary *summary,
                   fs::path *writtenDirectory,
                   std::vector<GameExporter::SceneSource> *sceneSources) {
	OutputDirectory output;
	const auto appendIssue = [&](std::string issue, const fs::path &scenePath,
	                             SceneObjectId objectId,
	                             const fs::path &scriptPath,
	                             const fs::path &assetPath,
	                             const fs::path &locationPath = {},
	                             GameExportField field = GameExportField::NONE,
	                             const fs::path &transitionScenePath = {},
	                             SceneObjectId transitionObjectId = 0) {
		if (!error.empty()) {
			error += "\n\n";
		}
		error += issue;
		if (issues) {
			issues->push_back(
			    {std::move(issue), scenePath, objectId, scriptPath, assetPath,
			     locationPath, field, transitionScenePath, transitionObjectId, {}});
		}
	};
	// 出力前に、同じ検査で独立して直せる問題をまとめる。
	const auto reportIssue = [&](std::string issue) {
		appendIssue(std::move(issue), {}, 0, {}, {});
	};

	try {
		error.clear();
		if (issues) {
			issues->clear();
		}
		const bool startupSettingsValid = ValidateExportConfig(options.config, reportIssue);

		fs::path destination, existingOutputParent;
		CheckExportDestination(options, destination, existingOutputParent, appendIssue);

		const auto runtimeRoot = CheckExportRuntime(options, appendIssue);

		const auto prepared = PrepareGameExportScenes(scene, options, destination, runtimeRoot,
		                                              startupSettingsValid, appendIssue);
		const auto &[graph, assets, config, scenePaths] = prepared;

		if (!error.empty()) {
			return false;
		}

		const auto plan = PlanExportCopies(destination, runtimeRoot, scenePaths, assets);

		const auto text = SerializeExportText(graph, config, scenePaths, destination, writeOutput);

		auto result = MeasureExport(plan, assets, text, appendIssue);

		if (!error.empty()) {
			return false;
		}

		if (!CheckExportSpace(existingOutputParent, destination, result.contentBytes, appendIssue)) {
			return false;
		}

		if (!writeOutput) {
			FinishExportCheck(result, plan, graph, summary);
			return true;
		}

		if (!CreateExportOutput(output, destination, appendIssue)) {
			return false;
		}

		WriteExportFiles(output, plan, assets, graph, text, runtimeRoot, destination);

		CompleteGameExport(output, destination, writtenDirectory, graph, scenePaths, sceneSources);

		return true;
	} catch (const OutputFileError &e) {
		appendIssue(std::string(e.what()) + output.Cleanup(), {}, 0, {}, {},
		            e.GetPath(), e.IsReadingSource() ? GameExportField::NONE
		                                            : GameExportField::OUTPUT_FOLDER);
		return false;
	} catch (const std::exception &e) {
		appendIssue(std::string(e.what()) + output.Cleanup(), {}, 0, {}, {});
		return false;
	} catch (...) {
		appendIssue("An unknown error interrupted game export preparation or writing." +
		                output.Cleanup(), {}, 0, {}, {});
		return false;
	}
}
} // namespace

GameExporter::PackageMetadata
GameExporter::ReadPackageMetadata(const std::filesystem::path &directory) {
	if (!directory.is_absolute()) {
		return {};
	}
	std::ifstream input(directory / L"game.json", std::ios::binary | std::ios::ate);
	const auto size = static_cast<std::streamoff>(input.tellg());
	constexpr std::streamoff maxMetadataFileSize = 64 * 1024;
	if (size <= 0 || size >= maxMetadataFileSize) {
		return {};
	}

	std::string text(static_cast<std::size_t>(size), '\0');
	input.seekg(0);
	if (!input.read(text.data(), static_cast<std::streamsize>(size)) ||
	    input.peek() != std::char_traits<char>::eof() || input.bad()) {
		return {};
	}
	const auto data = nlohmann::json::parse(text, nullptr, false);
	PackageMetadata metadata;
	if (const auto id = data.find("exportId"); id != data.end() && id->is_string()) {
		const auto &value = id->get_ref<const std::string &>();
		if (value.size() == 32 && value.find_first_not_of("0123456789abcdef") == std::string::npos) {
			metadata.id = value;
		}
	}
	const auto support = data.find("supportsFreshStart");
	metadata.supportsFreshStart =
	    support != data.end() && support->is_boolean() && support->get<bool>();
	return metadata;
}

bool GameExporter::Check(const Scene &scene, const GameExportOptions &options,
                         std::string &error, std::vector<GameExportIssue> *issues,
                         CheckSummary *summary) {
	if (summary) {
		*summary = {};
	}
	return ProcessExport(scene, options, error, false, issues, summary, nullptr, nullptr);
}

bool GameExporter::Export(const Scene &scene, const GameExportOptions &options,
                          std::string &error, std::vector<GameExportIssue> *issues,
                          std::filesystem::path *writtenDirectory,
                          std::vector<SceneSource> *sceneSources) {
	if (writtenDirectory) {
		writtenDirectory->clear();
	}
	if (sceneSources) {
		sceneSources->clear();
	}
	return ProcessExport(scene, options, error, true, issues, nullptr,
	                     writtenDirectory, sceneSources);
}
