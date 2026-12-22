/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_API_FILENAME_H
#define HAVE_QUICKDC_API_FILENAME_H

#include <string>
#include <string_view>

namespace QuickDC {

/** The longest name safeFileName() answers with, in bytes: room for a suffix under the 255 file systems allow. */
inline constexpr size_t SAFE_NAME_MAX = 200;

/**
 * A name somebody else chose, as one a file may be saved under on any platform:
 * its last part, never hidden, never a device, and with nothing in it that a file
 * system or a file manager would read as something other than a name.
 *
 * Every download of a remote name goes through this.
 *
 * @return empty where nothing is left to call a file.
 */
std::string safeFileName(std::string_view remote);

/** 'text' cut to at most 'length' bytes, never inside a UTF-8 character. */
std::string_view cutText(std::string_view text, size_t length);

/** Whether a file of this name is a picture this shows: what is fetched unasked is held to it. */
bool isPictureName(std::string_view name);

}

#endif // HAVE_QUICKDC_API_FILENAME_H
