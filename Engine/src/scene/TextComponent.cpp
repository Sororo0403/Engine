#include "scene/TextComponent.h"
#include "platform/windows/StringConversion.h"
#include "platform/windows/PathUtils.h"
#include <algorithm>

namespace {
bool IsValidFont(const std::filesystem::path &asset, const std::string &family) {
	if (!asset.empty())
		return PathUtils::IsFontFile(asset) &&
		       asset.native().find(L'\0') == std::wstring::npos;
	return !family.empty() && family.size() <= 256 &&
	       family.find('\0') == std::string::npos &&
	       !StringConversion::Utf8ToWide(family).empty();
}
} // namespace

bool TextComponent::IsValid() const {
	return text.size() <= kMaximumTextBytes &&
	       text.find('\0') == std::string::npos &&
	       (text.empty() || !StringConversion::Utf8ToWide(text).empty()) &&
	       IsValidFont(fontAsset, fontFamily) && fontSize >= 1 && fontSize <= 512 &&
	       alignment >= Alignment::LEFT && alignment <= Alignment::RIGHT &&
	       verticalAlignment >= VerticalAlignment::TOP &&
	       verticalAlignment <= VerticalAlignment::BOTTOM &&
	       std::ranges::all_of(color, [](float value) {
		       return value >= 0 && value <= 1;
	       });
}
