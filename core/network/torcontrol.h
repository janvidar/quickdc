/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TORCONTROL_H
#define HAVE_QUICKDC_TORCONTROL_H

#include <cstdint>
#include <string>

/*
 * What speaking Tor's control protocol takes, shared by the onion service and the
 * Tor this client starts itself (control-spec.txt).
 */
namespace QuickDC { namespace TorControl {

/** host:port or [v6]:port; false where the text is not one. */
bool splitAddress(const std::string& text, std::string& host, uint16_t& port);

/** The value of KEY=... in a reply line, a QuotedString unquoted; empty where there is none. */
std::string field(const std::string& line, const std::string& key);

/** Whether a comma-separated list, such as PROTOCOLINFO's METHODS, names 'item'. */
bool listed(const std::string& list, const char* item);

/** 'text' as a QuotedString. */
std::string quoted(const std::string& text);

/**
 * "AUTHENTICATE <hex>" from the 32-byte cookie at 'path', or empty with 'why'
 * saying what was wrong with it.
 */
std::string cookieLine(const std::string& path, std::string& why);

} }

#endif // HAVE_QUICKDC_TORCONTROL_H
