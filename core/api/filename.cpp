/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "api/filename.h"

#include <samurai/stdc.h>

#include <algorithm>

namespace {

/* Longer than this it is part of the name rather than a type worth keeping when cut. */
constexpr size_t SUFFIX_MAX = 16;

/* What turns the text after it around or hides in it, so that "gpj.exe" reads as "exe.jpg". */
size_t bidiControl(std::string_view text, size_t at)
{
	const auto byte = [&](size_t n) { return at + n < text.size() ? static_cast<unsigned char>(text[at + n]) : 0; };
	if (byte(0) != 0xE2) return 0;
	const bool mark = byte(1) == 0x80 && (byte(2) == 0x8E || byte(2) == 0x8F || (byte(2) >= 0xAA && byte(2) <= 0xAE));
	const bool isolate = byte(1) == 0x81 && byte(2) >= 0xA6 && byte(2) <= 0xA9;
	return mark || isolate ? 3 : 0;
}

/* Windows opens the device whatever follows the first dot: "nul.txt" is NUL. */
bool isDevice(std::string_view name)
{
	std::string_view stem = name.substr(0, name.find('.'));
	while (!stem.empty() && stem.back() == ' ') stem.remove_suffix(1);

	for (const std::string_view device : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"})
		if (Samurai::Util::iequals(stem, device)) return true;

	return stem.size() == 4 && stem[3] >= '0' && stem[3] <= '9'
		&& (Samurai::Util::iequals(stem.substr(0, 3), "COM") || Samurai::Util::iequals(stem.substr(0, 3), "LPT"));
}

std::string_view trimmed(std::string_view text)
{
	const size_t first = text.find_first_not_of(" .");
	if (first == std::string_view::npos) return std::string_view();
	return text.substr(first, text.find_last_not_of(" .") - first + 1);
}

}

std::string_view QuickDC::cutText(std::string_view text, size_t length)
{
	if (text.size() <= length) return text;
	while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
	return text.substr(0, length);
}

std::string QuickDC::safeFileName(std::string_view remote)
{
	const size_t slash = remote.find_last_of("/\\");
	if (slash != std::string_view::npos) remote.remove_prefix(slash + 1);

	std::string name;
	name.reserve(remote.size());
	for (size_t n = 0; n < remote.size(); ++n)
	{
		if (const size_t skip = bidiControl(remote, n))
		{
			name += '_';
			n += skip - 1;
			continue;
		}

		const unsigned char c = static_cast<unsigned char>(remote[n]);
		if (c < 0x20 || c == 0x7f) name += ' ';
		else if (std::string_view("<>:\"|?*").find(remote[n]) != std::string_view::npos) name += '_';
		else name += remote[n];
	}

	name = std::string(trimmed(name));

	if (name.size() > SAFE_NAME_MAX)
	{
		const size_t dot = name.rfind('.');
		const std::string suffix = dot != std::string::npos && name.size() - dot <= SUFFIX_MAX ? name.substr(dot) : std::string();
		name = std::string(trimmed(cutText(name, SAFE_NAME_MAX - suffix.size()))) + suffix;
	}

	return isDevice(name) ? "_" + name : name;
}

bool QuickDC::isPictureName(std::string_view name)
{
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos) return false;

	const std::string_view suffix = name.substr(dot + 1);
	for (const std::string_view known : {"png", "jpg", "jpeg", "gif", "webp", "bmp"})
		if (Samurai::Util::iequals(suffix, known)) return true;
	return false;
}
