/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_UPDATE_INSTALL_H
#define HAVE_QUICKDC_UPDATE_INSTALL_H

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

/** This program's installation, as the platform describes it. */
Installation currentInstallation();

/**
 * Put 'package' (an UpdateReady's path) in place of 'here', as the program exits:
 * done before this returns on Linux and macOS, and on Windows by an installer
 * started detached, which waits for this process to go.
 *
 * @param relaunch start the new version once it is in place. On Windows the
 *        installer does that, when it is done.
 * @return false with 'why' saying so, leaving the installation as it was; true
 *         with 'why' filled in where it is in place and could not be started.
 */
bool install(const std::string& package, const Installation& here, std::string& why,
             bool relaunch = false);

}
}

#endif // HAVE_QUICKDC_UPDATE_INSTALL_H
