#include "graphics/material/TextureBindings.h"
#include "platform/windows/PathUtils.h"
#include "graphics/material/MaterialAsset.h"
#include <algorithm>
#include <optional>

void MaterialSlotBindings::SetPath(std::uint32_t slot, const std::filesystem::path &path) {
	const auto index = std::ranges::lower_bound(
	    slots, slot, {}, [](const auto &binding) { return binding.first; });
	if (index != slots.end() && index->first == slot) {
		if (path.empty())
			slots.erase(index);
		else
			index->second = path;
	} else if (!path.empty()) {
		slots.insert(index, {slot, path});
	}
}

const std::filesystem::path *MaterialSlotBindings::FindPath(std::size_t slot) const {
	const auto index = std::ranges::lower_bound(
	    slots, slot, {}, [](const auto &binding) { return binding.first; });
	return index != slots.end() && index->first == slot ? &index->second : nullptr;
}

bool MaterialSlotBindings::IsValid(bool materialAssets) const {
	std::optional<std::uint32_t> previous;

	for (const auto &[slot, path] : slots) {
		if (previous && slot <= *previous) {
			return false;
		}

		previous = slot;
		if (path.empty() || !path.has_filename() ||
		    path.native().find(L'\0') != std::wstring::npos ||
		    !(materialAssets ? MaterialSerializer::IsPath(path)
		                     : PathUtils::IsImageFile(path))) {
			return false;
		}
	}

	return true;
}
