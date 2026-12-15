/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/torcontrol.h"

#include <samurai/io/file.h>

#include <cstdlib>

bool QuickDC::TorControl::splitAddress(const std::string& text, std::string& host, uint16_t& port)
{
	const size_t colon = text.rfind(':');
	if (colon == std::string::npos || colon == 0 || colon + 1 == text.size()) return false;
	host = text.substr(0, colon);
	if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
	char* end = nullptr;
	const long number = std::strtol(text.c_str() + colon + 1, &end, 10);
	if (*end || number < 1 || number > 65535) return false;
	port = static_cast<uint16_t>(number);
	return true;
}

std::string QuickDC::TorControl::field(const std::string& line, const std::string& key)
{
	size_t at = 0;
	while ((at = line.find(key + "=", at)) != std::string::npos)
	{
		if (at == 0 || line[at - 1] == ' ' || line[at - 1] == '-') break;
		at += key.size();
	}
	if (at == std::string::npos) return std::string();

	const size_t from = at + key.size() + 1;
	std::string out;
	if (from < line.size() && line[from] == '"')
	{
		for (size_t n = from + 1; n < line.size() && line[n] != '"'; n++)
		{
			if (line[n] == '\\' && n + 1 < line.size()) n++;
			out += line[n];
		}
		return out;
	}
	const size_t end = line.find(' ', from);
	return line.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

bool QuickDC::TorControl::listed(const std::string& list, const char* item)
{
	size_t from = 0;
	while (from <= list.size())
	{
		const size_t comma = list.find(',', from);
		if (list.substr(from, comma == std::string::npos ? std::string::npos : comma - from) == item) return true;
		if (comma == std::string::npos) break;
		from = comma + 1;
	}
	return false;
}

std::string QuickDC::TorControl::quoted(const std::string& text)
{
	std::string out = "\"";
	for (const char c : text)
	{
		if (c == '"' || c == '\\') out += '\\';
		out += c;
	}
	return out + "\"";
}

std::string QuickDC::TorControl::cookieLine(const std::string& path, std::string& why)
{
	Samurai::IO::File file(path);
	char raw[64];
	const ssize_t read = file.open(Samurai::IO::File::Mode::Read) ? file.read(raw, sizeof(raw)) : -1;
	if (read != 32)
	{
		why = "Tor's cookie file " + path + " could not be read";
		return std::string();
	}

	static const char hex[] = "0123456789ABCDEF";
	std::string line = "AUTHENTICATE ";
	for (ssize_t n = 0; n < read; n++)
	{
		line += hex[static_cast<uint8_t>(raw[n]) >> 4];
		line += hex[static_cast<uint8_t>(raw[n]) & 0x0F];
	}
	return line;
}
