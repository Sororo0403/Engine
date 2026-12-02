#include "SceneAnimationClipSerializer.h"
#include "SceneJsonReaders.h"
#include "animation/AnimationClipAsset.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/SceneObject.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <utility>

namespace {
using SceneJsonReaders::Json;
using SceneJsonReaders::ReadArray;
using SceneJsonReaders::ReadChoice;

const std::array<const char *, 7> kClipProperties{
    "position", "opacity", "translation", "rotation", "scale", "sizeDelta",
    "uiRotation"};
const std::array<const char *, 5> kClipInterpolation{
    "linear", "smooth", "step", "easeOutCubic", "easeOutBack"};

Json WriteClipContent(const AnimationClipComponent &clip) {
	Json tracks = Json::array();
	for (const auto &track : clip.tracks) {
		Json keys = Json::array();
		std::ranges::transform(track.keys, std::back_inserter(keys),
		                       [](const AnimationClipKey &key) -> Json {
			                       return {{"time", key.seconds}, {"value", key.value}};
		                       });
		tracks.push_back({
		    {"target", track.target},
		    {"property", kClipProperties[static_cast<std::size_t>(track.property)]},
		    {"interpolation", kClipInterpolation[static_cast<std::size_t>(track.interpolation)]},
		    {"keys", std::move(keys)}});
	}
	return {{"duration", clip.duration}, {"tracks", std::move(tracks)}};
}

AnimationClipTrack ReadClipTrack(const Json &entry) {
	const auto &keys = entry.at("keys");
	const auto &target = entry.at("target");
	if (!target.is_number_unsigned() || !keys.is_array() ||
	    keys.size() > AnimationClipComponent::kMaximumKeys)
		throw std::runtime_error("Animation Clip track is invalid.");

	AnimationClipTrack track;
	track.target = target.get<SceneObjectId>();
	track.property = ReadChoice<AnimationClipTrack::Property>(
	    entry.at("property"), kClipProperties);
	track.interpolation = ReadChoice<AnimationClipTrack::Interpolation>(
	    entry.at("interpolation"), kClipInterpolation);
	track.keys.clear();
	track.keys.reserve(keys.size());
	for (const auto &key : keys) {
		const auto &time = key.at("time");
		if (!time.is_number())
			throw std::runtime_error("Animation Clip time must be numeric.");
		const auto sample = ReadArray<4>(key.at("value"));
		track.keys.push_back({time.get<float>(), sample});
	}
	return track;
}

AnimationClipComponent ReadClipContent(const Json &value) {
	const auto &tracks = value.at("tracks");
	const auto &duration = value.at("duration");
	if (!duration.is_number() || !tracks.is_array() ||
	    tracks.size() > AnimationClipComponent::kMaximumTracks)
		throw std::runtime_error("Animation Clip fields are invalid.");

	AnimationClipComponent clip;
	clip.duration = duration.get<float>();
	clip.tracks.reserve(tracks.size());
	for (const auto &entry : tracks)
		clip.tracks.push_back(ReadClipTrack(entry));
	return clip;
}

Json WriteClipPlayer(const AnimationClipComponent &player) {
	Json bindings = Json::array();
	for (const auto &[slot, target] : player.bindings)
		bindings.push_back({{"slot", slot}, {"target", target}});
	return {{"asset", PathUtils::ToUtf8(player.asset)},
	        {"playOnStart", player.playOnStart},
	        {"loop", player.loop},
	        {"bindings", std::move(bindings)}};
}

AnimationClipComponent ReadClipPlayer(const Json &item) {
	const auto &value = item.at("animationPlayer");
	const auto &bindings = value.at("bindings");
	if (item.contains("animationClip") || !bindings.is_array() ||
	    bindings.size() > AnimationClipComponent::kMaximumTracks)
		throw std::runtime_error("Animation Player fields are invalid.");

	AnimationClipComponent player;
	player.usesAsset = true;
	player.asset = PathUtils::FromUtf8(value.at("asset").get<std::string>());
	player.playOnStart = value.at("playOnStart").get<bool>();
	player.loop = value.at("loop").get<bool>();
	player.bindings.reserve(bindings.size());
	for (const auto &binding : bindings) {
		if (!binding.at("slot").is_number_unsigned() ||
		    !binding.at("target").is_number_unsigned())
			throw std::runtime_error("Animation Player binding is invalid.");
		player.bindings.emplace_back(binding.at("slot").get<SceneObjectId>(),
		                             binding.at("target").get<SceneObjectId>());
	}
	return player;
}

} // namespace

void SceneAnimationClipSerializer::Write(Json &item, const SceneObject &object) {
	if (object.animationClip && object.animationClip->usesAsset) {
		item["animationPlayer"] = WriteClipPlayer(*object.animationClip);
	} else if (object.animationClip) {
		const auto &clip = *object.animationClip;
		auto content = WriteClipContent(clip);
		content["playOnStart"] = clip.playOnStart;
		content["loop"] = clip.loop;
		item["animationClip"] = std::move(content);
	}
}

void SceneAnimationClipSerializer::Read(const Json &item, SceneObject &object) {
	if (item.contains("animationPlayer")) {
		object.animationClip = ReadClipPlayer(item);
	} else if (item.contains("animationClip")) {
		const auto &value = item.at("animationClip");
		auto clip = ReadClipContent(value);
		clip.playOnStart = value.at("playOnStart").get<bool>();
		clip.loop = value.value("loop", false);
		object.animationClip = std::move(clip);
	}
}

namespace {
constexpr auto kClipAssetFormat = "EngineAnimationClip";
constexpr int kClipAssetVersion = 1;

std::string ReadClipAssetText(const std::filesystem::path &path) {
	const auto file = PathUtils::ResolveFromExecutable(path);
	constexpr std::uintmax_t kMaximumBytes = 1024 * 1024;
	const auto size = std::filesystem::file_size(file);
	if (size > kMaximumBytes)
		throw std::runtime_error("Animation Clip is too large.");

	std::ifstream input(file, std::ios::binary);
	std::string content(static_cast<std::size_t>(size), '\0');
	if (!input.read(content.data(), static_cast<std::streamsize>(size)) ||
	    input.peek() != std::char_traits<char>::eof())
		throw std::runtime_error("Could not read Animation Clip.");
	return content;
}

bool ValidClipAsset(const AnimationClipComponent &clip) {
	return !clip.usesAsset && clip.IsValid() &&
	       std::ranges::all_of(clip.tracks, [](const auto &track) {
		       return track.target > 0 &&
		              track.target <= AnimationClipComponent::kMaximumTracks;
	       });
}
} // namespace

bool AnimationClipAsset::IsPath(const std::filesystem::path &path) {
	return PathUtils::HasTypedJsonExtension(path, ".clip");
}

bool AnimationClipAsset::Load(const std::filesystem::path &path,
                              AnimationClipComponent &clip, std::string &error) {
	try {
		if (!IsPath(path))
			throw std::runtime_error("Choose an Animation Clip (.clip.json).");
		const auto document = Json::parse(ReadClipAssetText(path));
		if (document.at("format") != kClipAssetFormat ||
		    document.at("version") != kClipAssetVersion)
			throw std::runtime_error("Unsupported Animation Clip asset format.");
		auto loaded = ReadClipContent(document.at("clip"));
		if (!ValidClipAsset(loaded))
			throw std::runtime_error("Animation Clip has invalid keys or slots.");
		clip = std::move(loaded);
		error.clear();
		return true;
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

bool AnimationClipAsset::Save(const std::filesystem::path &path,
                              const AnimationClipComponent &clip,
                              std::string &error, bool overwrite) {
	try {
		if (!IsPath(path) || !ValidClipAsset(clip))
			throw std::runtime_error("Animation Clip has an invalid filename, keys or slots.");

		auto content = Json{{"format", kClipAssetFormat}, {"version", kClipAssetVersion},
		                    {"clip", WriteClipContent(clip)}}.dump(2);
		content += '\n';
		return FileUtils::WriteTextAtomically(path, content, error, overwrite);
	} catch (const std::exception &e) {
		error = e.what();
		return false;
	}
}

bool AnimationClipAsset::Resolve(const AnimationClipComponent &player,
                                 AnimationClipComponent &clip, std::string &error) {
	if (!player.usesAsset || !player.IsValid()) {
		error = "Animation Player settings are invalid.";
		return false;
	}

	AnimationClipComponent loaded;
	if (!Load(player.asset, loaded, error))
		return false;
	std::array<SceneObjectId, AnimationClipComponent::kMaximumTracks + 1> targets{};
	for (const auto &[slot, target] : player.bindings)
		targets[slot] = target;

	std::array<bool, AnimationClipComponent::kMaximumTracks + 1> missingSlots{};
	for (auto &track : loaded.tracks) {
		const auto slot = track.target;
		const auto target = targets[slot];
		if (!target) {
			missingSlots[slot] = true;
			continue;
		}
		track.target = target;
	}

	std::string missingBindings;
	for (std::size_t slot = 1; slot < missingSlots.size(); ++slot) {
		if (!missingSlots[slot])
			continue;
		if (!missingBindings.empty())
			missingBindings += ", ";
		missingBindings += "Binding " + std::to_string(slot);
	}
	if (!missingBindings.empty()) {
		error = "Assign objects under Animation Player > Clip Bindings (" +
		        missingBindings + ").";
		return false;
	}

	if (!loaded.IsValid()) {
		error = "Animation Player bindings animate the same property more than once.";
		return false;
	}

	// 再生方法はアセットの内容ではなく、シーン内のプレイヤーから引き継ぐ。
	loaded.playOnStart = player.playOnStart;
	loaded.loop = player.loop;
	clip = std::move(loaded);
	error.clear();
	return true;
}
