/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_USERCOMMAND_H
#define HAVE_QUICKDC_USERCOMMAND_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace QuickDC {

/** Something a user command asks before it is sent: one of 'choices', or free text where there are none. */
struct UserCommandQuestion {
	std::string text;
	std::vector<std::string> choices;
	size_t chosen = 0;

	bool operator==(const UserCommandQuestion&) const = default;
};

/** A command a hub offers for its users to be right clicked with: ADC's UCMD. */
struct UserCommand {
	enum Context : unsigned {
		OnHub = 1,
		OnUser = 2,
		OnSearchResult = 4,
		OnFileList = 8
	};

	/** Never used twice while the core runs, so that one kept too long names nothing else. */
	uint64_t id = 0;

	/** The submenus it is in, and its own name last. Never empty. */
	std::vector<std::string> path;
	unsigned contexts = 0;

	/** A line between the commands around it, with nothing to run. */
	bool separator = false;
	std::vector<UserCommandQuestion> questions;

	bool operator==(const UserCommand&) const = default;
};

}

#endif // HAVE_QUICKDC_USERCOMMAND_H
