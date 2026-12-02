#include "platform/windows/PathUtils.h"
#include "platform/windows/StringConversion.h"

#include <Windows.h>
#include <algorithm>
#include <stdexcept>
#include <string>

std::filesystem::path PathUtils::GetExecutablePath() {
	std::wstring buffer(32768, L'\0');

	const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
	                                        static_cast<DWORD>(buffer.size()));

	if (length == 0 || length >= buffer.size()) {
		return {};
	}

	buffer.resize(length);

	return std::filesystem::path(buffer);
}

std::filesystem::path PathUtils::GetExecutableDirectory() {
	return GetExecutablePath().parent_path();
}

std::filesystem::path
PathUtils::ResolveFromExecutable(const std::filesystem::path &path) {
	if (path.empty()) {
		throw std::invalid_argument("ファイルのパスが空です。");
	}

	if (path.is_absolute()) {
		return path.lexically_normal();
	}

	if (path.has_root_path()) {
		throw std::invalid_argument(
		    "ドライブやルートに対する相対パスは使用できません。");
	}

	const auto directory = GetExecutableDirectory();

	if (directory.empty()) {
		throw std::runtime_error(
		    "実行ファイルのフォルダを取得できませんでした。");
	}

	return (directory / path).lexically_normal();
}

std::string PathUtils::ToUtf8(const std::filesystem::path &path) {
	const auto text = path.generic_u8string();
	return std::string(reinterpret_cast<const char *>(text.data()),
	                   text.size());
}

bool PathUtils::IsSameFile(const std::filesystem::path &first,
                           const std::filesystem::path &second) {
	if (first.empty() || second.empty()) {
		return false;
	}
	auto firstPath = ResolveFromExecutable(first);
	auto secondPath = ResolveFromExecutable(second);
	firstPath.make_preferred();
	secondPath.make_preferred();

	if (CompareStringOrdinal(firstPath.c_str(), -1, secondPath.c_str(), -1,
	                         TRUE) == CSTR_EQUAL) {
		return true;
	}

	std::error_code error;
	return std::filesystem::equivalent(firstPath, secondPath, error);
}

std::filesystem::path PathUtils::FromUtf8(std::string_view text) {
	if (text.empty()) {
		return {};
	}

	const auto wide = StringConversion::Utf8ToWide(text);

	if (wide.empty() || text.find('\0') != std::string_view::npos) {
		throw std::invalid_argument("ファイルパスのUTF-8文字列が無効です。");
	}

	return std::filesystem::path(wide);
}

std::filesystem::path PathUtils::FromPathInput(std::string_view text) {
	const auto first = text.find_first_not_of(" \t\r\n");
	const auto last = text.find_last_not_of(" \t\r\n");
	if (first != std::string_view::npos && first < last &&
	    text[first] == '"' && text[last] == '"') {
		text = text.substr(first + 1, last - first - 1);
	}
	return FromUtf8(text);
}

std::filesystem::path PathUtils::FromPathSearch(std::string_view text) {
	const auto first = text.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos) {
		return {};
	}
	const auto last = text.find_last_not_of(" \t\r\n");
	try {
		auto path = FromPathInput(text.substr(first, last - first + 1));
		return path.make_preferred();
	} catch (const std::invalid_argument &) {
		return {};
	}
}

bool PathUtils::MatchesPathSearch(std::filesystem::path path,
                                 const std::filesystem::path &searchPath) {
	return !searchPath.empty() && !path.empty() &&
	       FindStringOrdinal(FIND_FROMSTART, path.make_preferred().c_str(), -1,
	                         searchPath.c_str(), -1, TRUE) >= 0;
}

bool PathUtils::HasExtension(const std::filesystem::path &path,
                             std::string_view extension) {
	const std::string actual = ToUtf8(path.extension());

	if (actual.size() != extension.size()) {
		return false;
	}

	for (std::size_t i = 0; i < actual.size(); ++i) {
		const auto toLowerAscii = [](unsigned char value) {
			if (value >= 'A' && value <= 'Z') {
				return static_cast<unsigned char>(value + ('a' - 'A'));
			}

			return value;
		};

		if (toLowerAscii(static_cast<unsigned char>(actual[i])) !=
		    toLowerAscii(static_cast<unsigned char>(extension[i]))) {
			return false;
		}
	}

	return true;
}

bool PathUtils::HasTypedJsonExtension(const std::filesystem::path &path,
                                      std::string_view typeExtension) {
	return HasExtension(path, ".json") && HasExtension(path.stem(), typeExtension);
}

namespace {
int HexDigit(char value) {
	if (value >= '0' && value <= '9') {
		return value - '0';
	}

	if (value >= 'a' && value <= 'f') {
		return value - 'a' + 10;
	}

	if (value >= 'A' && value <= 'F') {
		return value - 'A' + 10;
	}

	return -1;
}
} // namespace

std::filesystem::path PathUtils::DecodeRelativeUri(std::string_view uri) {
	std::string decoded;
	decoded.reserve(uri.size());

	for (std::size_t i = 0; i < uri.size(); ++i) {
		if (uri[i] != '%') {
			decoded += uri[i];
			continue;
		}

		if (i + 2 >= uri.size() || HexDigit(uri[i + 1]) < 0 || HexDigit(uri[i + 2]) < 0) {
			throw std::invalid_argument("相対URIのパーセント表記が無効です。");
		}

		decoded += static_cast<char>(HexDigit(uri[i + 1]) * 16 + HexDigit(uri[i + 2]));
		i += 2;
	}

	const auto path = FromUtf8(decoded);

	if (path.empty() || path.has_root_path() ||
	    decoded.find(':') != std::string::npos ||
	    decoded.find('\0') != std::string::npos) {
		throw std::invalid_argument(
		    "URIにはローカルの相対パスを指定してください。");
	}

	return path;
}

bool PathUtils::IsFontFile(const std::filesystem::path &path) {
	return HasExtension(path, ".ttf") || HasExtension(path, ".otf");
}

bool PathUtils::IsImageFile(const std::filesystem::path &path) {
	constexpr std::string_view extensions[]{
	    ".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff", ".gif"};
	return std::ranges::any_of(extensions, [&](std::string_view extension) {
		return HasExtension(path, extension);
	});
}

namespace {
bool IsReservedDeviceName(std::wstring_view base) {
	constexpr std::wstring_view names[]{L"CON", L"PRN", L"AUX", L"NUL"};
	if (std::ranges::find(names, base) != std::ranges::end(names))
		return true;
	if (base.size() != 4 || !(base.starts_with(L"COM") || base.starts_with(L"LPT")))
		return false;
	return std::wstring_view{L"123456789\u00b9\u00b2\u00b3"}.find(base.back()) !=
	       std::wstring_view::npos;
}
} // namespace

bool PathUtils::IsValidFileName(const std::filesystem::path &name) {
	const auto &text = name.native();
	if (text.empty() || text.size() > 255 || name.has_root_path() ||
	    name.has_parent_path() || text.back() == L'.' || text.back() == L' ' ||
	    text.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos) {
		return false;
	}

	if (std::ranges::any_of(text, [](wchar_t character) { return character < 32; }))
		return false;

	auto base = text.substr(0, text.find(L'.'));

	while (!base.empty() && base.back() == L' ') {
		base.pop_back();
	}

	std::ranges::transform(base, base.begin(), [](wchar_t character) {
		return character >= L'a' && character <= L'z'
		           ? static_cast<wchar_t>(character - (L'a' - L'A'))
		           : character;
	});
	return !IsReservedDeviceName(base);
}

std::filesystem::path
PathUtils::RelativeInside(const std::filesystem::path &root,
                          const std::filesystem::path &path) {
	if (root.empty() || path.empty() ||
	    root.native().find(L'\0') != std::wstring::npos ||
	    path.native().find(L'\0') != std::wstring::npos) {
		throw std::invalid_argument(
		    "Root and target paths must be nonempty and valid.");
	}

	auto a = root.begin(), b = path.begin();

	for (; a != root.end(); ++a, ++b) {
		if (b == path.end() || CompareStringOrdinal(a->c_str(), -1, b->c_str(),
		                                            -1, TRUE) != CSTR_EQUAL) {
			throw std::runtime_error("A path is outside the selected root: " +
			                         PathUtils::ToUtf8(path));
		}
	}

	std::filesystem::path relative;

	for (; b != path.end(); ++b) {
		relative /= *b;
	}

	return relative;
}

std::filesystem::path PathUtils::AfterMove(
    const std::filesystem::path &path,
    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves) {
	if (path.empty()) {
		return {};
	}

	const auto normalized = path.lexically_normal();
	for (const auto &[source, destination] : moves) {
		try {
			const auto relative = RelativeInside(source.lexically_normal(), normalized);
			return relative.empty() ? destination : destination / relative;
		} catch (const std::runtime_error &) {
			// この移動元の外にある場合は、次の移動元を確認する。
		}
	}
	return path;
}

bool PathUtils::IsModelFile(const std::filesystem::path &path) {
	return HasExtension(path, ".glb") || HasExtension(path, ".gltf") ||
	       HasExtension(path, ".obj");
}
