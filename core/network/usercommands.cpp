/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/usercommands.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <iterator>
#include <locale>
#include <sstream>

namespace {

constexpr std::string_view LINE = "line:";

/* Separated by '/', where "//" is one that belongs to the text. */
std::vector<std::string> splitSlashes(std::string_view text)
{
	std::vector<std::string> parts(1);
	for (size_t n = 0; n < text.size(); n++)
	{
		if (text[n] != '/')
			parts.back() += text[n];
		else if (n + 1 < text.size() && text[n + 1] == '/')
		{
			parts.back() += '/';
			n++;
		}
		else
			parts.emplace_back();
	}
	return parts;
}

/* The keyword at 'at', where "%[...]" starts there, and nothing where it does not. */
std::optional<std::string_view> keywordAt(std::string_view text, size_t at)
{
	if (text.substr(at, 2) != "%[") return std::nullopt;
	const size_t end = text.find(']', at + 2);
	if (end == std::string_view::npos) return std::nullopt;
	return text.substr(at + 2, end - at - 2);
}

/* What each distinct "line:" keyword holds, in order. */
std::vector<std::string_view> lineKeywords(std::string_view text)
{
	std::vector<std::string_view> found;
	for (size_t at = 0; at < text.size(); at++)
	{
		if (text[at] != '%') continue;

		const auto keyword = keywordAt(text, at);
		if (!keyword)
		{
			/* Past what follows, so that the second half of "%%" starts nothing. */
			at++;
			continue;
		}
		at += keyword->size() + 2;

		if (keyword->starts_with(LINE) && std::ranges::find(found, *keyword) == found.end())
			found.push_back(*keyword);
	}
	return found;
}

/* "caption/default/value0/value1...", or text where it is not all of that. */
QuickDC::UserCommandQuestion question(std::string_view text)
{
	const std::vector<std::string> parts = splitSlashes(text);
	if (parts.size() >= 4)
	{
		size_t chosen = 0;
		const char* end = parts[1].data() + parts[1].size();
		const auto parsed = std::from_chars(parts[1].data(), end, chosen);
		if (parsed.ec == std::errc() && parsed.ptr == end && chosen < parts.size() - 2)
			return {parts[0], {parts.begin() + 2, parts.end()}, chosen};
	}
	return {std::string(text), {}, 0};
}

/*
 * C99's, less the newline and tab: a hub chooses what follows the '%', and what
 * strftime() does with one it does not know is undefined, on Windows an abort.
 */
constexpr std::string_view CONVERSIONS = "aAbBcCdDeFgGhHIjmMprRSTuUVwWxXyYzZ";

}

QuickDC::UserCommands::Change QuickDC::UserCommands::offer(const std::string& name, unsigned contexts,
                                                           const std::string& text, bool separator)
{
	contexts &= UserCommand::OnHub | UserCommand::OnUser | UserCommand::OnSearchResult | UserCommand::OnFileList;
	if (!contexts || name.size() > MAX_NAME || text.size() > MAX_TEXT || (text.empty() && !separator)) return {};

	Entry entry{name, separator ? std::string() : text, {}};
	entry.command.contexts = contexts;
	entry.command.separator = separator;
	entry.command.path = splitSlashes(name);
	std::erase(entry.command.path, std::string());
	entry.command.questions = userCommandQuestions(entry.text);
	if (entry.command.path.empty() || entry.command.path.size() > MAX_DEPTH
	    || entry.command.questions.size() > MAX_QUESTIONS) return {};

	Change change;
	for (auto it = entries.begin(); it != entries.end();)
	{
		if (it->name != name || !(it->command.contexts & contexts))
		{
			++it;
			continue;
		}
		if (it->command.contexts == contexts && it->text == entry.text && it->command.separator == separator)
			return {};
		change.withdrawn.push_back(it->command.id);
		it = entries.erase(it);
	}

	if (entries.size() >= MAX_COMMANDS) return change;

	static std::atomic<uint64_t> last{0};
	entry.command.id = ++last;
	change.offered = entry.command;
	entries.push_back(std::move(entry));
	return change;
}

QuickDC::UserCommands::Change QuickDC::UserCommands::withdraw(const std::string& name)
{
	Change change;
	for (const Entry& entry : entries)
		if (entry.name == name) change.withdrawn.push_back(entry.command.id);
	std::erase_if(entries, [&](const Entry& entry) { return entry.name == name; });
	return change;
}

const QuickDC::UserCommand* QuickDC::UserCommands::find(uint64_t id) const
{
	const auto found = std::ranges::find(entries, id, [](const Entry& entry) { return entry.command.id; });
	return found == entries.end() ? nullptr : &found->command;
}

const std::string& QuickDC::UserCommands::textOf(uint64_t id) const
{
	static const std::string none;
	const auto found = std::ranges::find(entries, id, [](const Entry& entry) { return entry.command.id; });
	return found == entries.end() ? none : found->text;
}

std::vector<QuickDC::UserCommandQuestion> QuickDC::userCommandQuestions(std::string_view text)
{
	std::vector<UserCommandQuestion> questions;
	for (const std::string_view keyword : lineKeywords(text))
		questions.push_back(question(keyword.substr(LINE.size())));
	return questions;
}

std::string QuickDC::expandUserCommand(std::string_view text, const UserCommandFields& fields,
                                       const std::vector<std::string>& answers, const std::tm& when,
                                       const std::function<std::string(const std::string&)>& escape)
{
	const std::vector<std::string_view> asked = lineKeywords(text);

	std::string out;
	for (size_t at = 0; at < text.size(); at++)
	{
		if (text[at] != '%' || at + 1 == text.size())
		{
			out += text[at];
			continue;
		}

		if (const auto keyword = keywordAt(text, at))
		{
			at += keyword->size() + 2;

			const auto line = std::ranges::find(asked, *keyword);
			const size_t answer = static_cast<size_t>(line - asked.begin());
			if (line != asked.end())
			{
				if (answer < answers.size()) out += escape(answers[answer]);
			}
			else if (const auto field = fields.find(*keyword); field != fields.end())
				out += escape(field->second);
			continue;
		}

		const char conversion = text[++at];
		if (conversion == '%')
			out += '%';
		else if (CONVERSIONS.find(conversion) != std::string_view::npos)
		{
			std::ostringstream formatted;
			std::use_facet<std::time_put<char>>(formatted.getloc())
				.put(std::ostreambuf_iterator<char>(formatted), formatted, ' ', &when, conversion);
			out += escape(formatted.str());
		}
		else
		{
			out += '%';
			out += conversion;
		}
	}
	return out;
}
