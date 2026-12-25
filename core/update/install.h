/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_UPDATE_INSTALL_H
#define HAVE_QUICKDC_UPDATE_INSTALL_H

#include <cstdint>
#include <string>

namespace QuickDC {
namespace Update {

/**
 * Where this program is installed, so that it can be replaced. What is set
 * depends on the platform, and an empty one means "not installed in a way an
 * update can replace", which is a build run from its build tree.
 */
struct Installation {
	/** Linux: the AppImage that is running ($APPIMAGE). */
	std::string appImage;
	/** macOS: the .app bundle that is running. */
	std::string bundle;
	/** Windows: the executable that is running, in the directory the installer chose. */
	std::string executable;
};

/** A package as an UpdateReady names it, with what the feed signed for. */
struct Package {
	std::string path;
	uint64_t size = 0;
	std::string sha256;
};

/** Whether the file at 'path' is 'size' bytes with that SHA-256, in lower case hex. */
bool matches(const std::string& path, uint64_t size, const std::string& sha256);

/** This program's installation, as the platform describes it. */
Installation currentInstallation();

/**
 * Put 'package' in place of 'here', as the program exits:
 * done before this returns on Linux and macOS, and on Windows by an installer
 * started detached, which waits for this process to go.
 *
 * It may have waited for days since it was downloaded, so it is held to what was
 * signed for again, and what is checked is the copy that is installed.
 *
 * @param relaunch start the new version once it is in place. On Windows the
 *        installer does that, when it is done.
 * @param networkMode what to start it with as --network-mode, for a run that was
 *        started so; empty for none. Without it the new version would connect as
 *        the settings say.
 * @return false with 'why' saying so, leaving the installation as it was; true
 *         with 'why' filled in where it is in place and could not be started.
 */
bool install(const Package& package, const Installation& here, std::string& why,
             bool relaunch = false, const std::string& networkMode = std::string());

}
}

#endif // HAVE_QUICKDC_UPDATE_INSTALL_H
