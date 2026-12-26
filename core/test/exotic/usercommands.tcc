/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/* User commands (UCMD): which are kept, what they ask, and what is made of their text. */

#include "quickdc.h"
#include "network/usercommands.h"

#include <string>
#include <vector>

using QuickDC::UserCommand;
using QuickDC::UserCommands;

namespace {

/* 2026-03-04 05:06:07, a Wednesday. */
std::tm someTime()
{
	std::tm when{};
	when.tm_year = 126;
	when.tm_mon = 2;
	when.tm_mday = 4;
	when.tm_hour = 5;
	when.tm_min = 6;
	when.tm_sec = 7;
	when.tm_wday = 3;
	when.tm_yday = 62;
	return when;
}

/* Each value in brackets, so that what was escaped can be seen. */
std::string expanded(const std::string& text, const QuickDC::UserCommandFields& fields = {},
                     const std::vector<std::string>& answers = {})
{
	return QuickDC::expandUserCommand(text, fields, answers, someTime(),
		[](const std::string& value) { return "<" + value + ">"; });
}

}

EXO_TEST(usercommands_a_name_is_a_path_of_submenus,
{
	UserCommands commands;
	const auto change = commands.offer("Hub/and//or/Kick", UserCommand::OnUser, "x", false);
	EXO_ASSERT(change.offered.has_value());
	EXO_ASSERT((change.offered->path == std::vector<std::string>{"Hub", "and/or", "Kick"}));
	EXO_ASSERT(commands.textOf(change.offered->id) == "x");
	return 1;
});

EXO_TEST(usercommands_one_that_cannot_be_shown_or_sent_is_not_kept,
{
	UserCommands commands;
	EXO_ASSERT(!commands.offer("/", UserCommand::OnUser, "x", false).offered);
	EXO_ASSERT(!commands.offer("a", 0, "x", false).offered);
	EXO_ASSERT(!commands.offer("a", 16, "x", false).offered);
	EXO_ASSERT(!commands.offer("a", UserCommand::OnUser, "", false).offered);
	EXO_ASSERT(!commands.offer("1/2/3/4/5/6/7/8/9", UserCommand::OnUser, "x", false).offered);
	EXO_ASSERT(!commands.offer(std::string(UserCommands::MAX_NAME + 1, 'a'), UserCommand::OnUser, "x", false).offered);
	EXO_ASSERT(!commands.offer("a", UserCommand::OnUser, std::string(UserCommands::MAX_TEXT + 1, 'a'), false).offered);
	EXO_ASSERT(commands.offer("a", UserCommand::OnUser, "", true).offered);
	return 1;
});

EXO_TEST(usercommands_the_same_name_replaces_only_where_the_contexts_meet,
{
	UserCommands commands;
	const auto user = commands.offer("Info", UserCommand::OnUser, "a", false);
	const auto hub = commands.offer("Info", UserCommand::OnHub, "b", false);
	EXO_ASSERT(hub.offered && hub.withdrawn.empty());

	const auto again = commands.offer("Info", UserCommand::OnUser, "a", false);
	EXO_ASSERT(!again.offered && again.withdrawn.empty());

	const auto other = commands.offer("Info", UserCommand::OnUser, "c", false);
	EXO_ASSERT(other.offered && other.offered->id != user.offered->id);
	EXO_ASSERT((other.withdrawn == std::vector<uint64_t>{user.offered->id}));
	EXO_ASSERT(!commands.find(user.offered->id));

	EXO_ASSERT_EQ_UINT(commands.withdraw("Info").withdrawn.size(), 2u);
	EXO_ASSERT(!commands.find(hub.offered->id));
	return 1;
});

EXO_TEST(usercommands_a_hub_cannot_offer_without_end,
{
	UserCommands commands;
	for (size_t n = 0; n < UserCommands::MAX_COMMANDS; n++)
		EXO_ASSERT(commands.offer("c" + std::to_string(n), UserCommand::OnUser, "x", false).offered);
	EXO_ASSERT(!commands.offer("more", UserCommand::OnUser, "x", false).offered);

	std::string asking;
	for (size_t n = 0; n <= UserCommands::MAX_QUESTIONS; n++) asking += "%[line:" + std::to_string(n) + "]";
	commands.clear();
	EXO_ASSERT(!commands.offer("asks", UserCommand::OnUser, asking, false).offered);
	return 1;
});

EXO_TEST(usercommands_questions_are_text_or_choices,
{
	const auto asked = QuickDC::userCommandQuestions(
		"%[line:Why] %[line:Why] %[line:How long/1/1 day/2//3 days/ever] %[line:Yes/no] %[line:a/9/b/c] %%[line:not]");
	EXO_ASSERT_EQ_UINT(asked.size(), 4u);
	EXO_ASSERT(asked[0].text == "Why" && asked[0].choices.empty());
	EXO_ASSERT(asked[1].text == "How long");
	EXO_ASSERT((asked[1].choices == std::vector<std::string>{"1 day", "2/3 days", "ever"}));
	EXO_ASSERT_EQ_UINT(asked[1].chosen, 1u);
	EXO_ASSERT(asked[2].text == "Yes/no" && asked[2].choices.empty());
	EXO_ASSERT(asked[3].text == "a/9/b/c" && asked[3].choices.empty());
	return 1;
});

EXO_TEST(usercommands_keywords_are_replaced_and_unknown_ones_are_nothing,
{
	EXO_ASSERT(expanded("+kick %[userNI] %[userXX]%[line:Why] %[line:Why]", {{"userNI", "bob"}}, {"spam"})
	           == "+kick <bob> <spam> <spam>");
	EXO_ASSERT(expanded("%[line:Why]") == "");
	EXO_ASSERT(expanded("%[open") == "%[open");
	return 1;
});

/* A nickname may hold anything, and must not be able to ask for a field of ours. */
EXO_TEST(usercommands_what_is_put_in_is_not_read_again,
{
	EXO_ASSERT(expanded("%[userNI]|%[line:q]", {{"userNI", "%[myEM]%Y"}, {"myEM", "secret"}}, {"100%[userNI]"})
	           == "<%[myEM]%Y>|<100%[userNI]>");
	return 1;
});

EXO_TEST(usercommands_time_is_as_strftime_has_it,
{
	EXO_ASSERT(expanded("%Y-%m-%d 100%% %q %") == "<2026>-<03>-<04> 100% %q %");
	EXO_ASSERT(expanded("%%[userNI]", {{"userNI", "bob"}}) == "%[userNI]");
	return 1;
});
