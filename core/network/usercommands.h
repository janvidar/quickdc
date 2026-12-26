/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_USERCOMMANDS_H
#define HAVE_QUICKDC_USERCOMMANDS_H

#include "api/usercommand.h"

#include <ctime>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace QuickDC {

/** The user commands one hub has offered over one connection. */
class UserCommands {
	public:
		static constexpr size_t MAX_COMMANDS = 512;
		static constexpr size_t MAX_NAME = 256;
		static constexpr size_t MAX_TEXT = 8192;
		static constexpr size_t MAX_DEPTH = 8;
		static constexpr size_t MAX_QUESTIONS = 16;

		struct Change {
			std::vector<uint64_t> withdrawn;
			std::optional<UserCommand> offered;
		};

		/**
		 * Take in a command as the hub sent it. It replaces one of the same name where
		 * their contexts overlap: hubs do use a name twice, for a user and for the hub.
		 */
		Change offer(const std::string& name, unsigned contexts, const std::string& text, bool separator);

		/** Forget every command of that name. */
		Change withdraw(const std::string& name);

		void clear() { entries.clear(); }

		const UserCommand* find(uint64_t id) const;

		/** What 'id' sends, before its keywords are replaced. */
		const std::string& textOf(uint64_t id) const;

	private:
		struct Entry {
			std::string name;
			std::string text;
			UserCommand command;
		};

		std::vector<Entry> entries;
};

/** What the keywords of a user command stand for: "myNI", "userCID", "hubNI" and so on. */
using UserCommandFields = std::map<std::string, std::string, std::less<>>;

/** The questions in 'text', each once, in the order their answers are given in. */
std::vector<UserCommandQuestion> userCommandQuestions(std::string_view text);

/**
 * 'text' with its keywords, answers and strftime() conversions replaced, each value put
 * through 'escape'. In one pass, so nothing in a nickname or an answer is read as a
 * keyword in its turn. An unknown keyword is replaced by nothing.
 */
std::string expandUserCommand(std::string_view text, const UserCommandFields& fields,
                              const std::vector<std::string>& answers, const std::tm& when,
                              const std::function<std::string(const std::string&)>& escape);

}

#endif // HAVE_QUICKDC_USERCOMMANDS_H
