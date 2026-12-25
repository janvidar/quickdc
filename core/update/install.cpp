/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "update/install.h"
#include "update/feed.h"

#include <samurai/crypto/digest/sha.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#if defined(__linux__) || defined(__APPLE__)
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
extern char** environ;
#endif

namespace fs = std::filesystem;

namespace {

[[maybe_unused]] const char* const NOT_THE_PACKAGE = "the update is no longer what was downloaded, so it was not installed";

}

bool QuickDC::Update::matches(const std::string& path, uint64_t size, const std::string& sha256)
{
	std::error_code ec;
	if (fs::file_size(path, ec) != size || ec) return false;

	std::ifstream in(path, std::ios::binary);
	Samurai::Crypto::Digest::Sha256 hash;
	char chunk[65536];
	while (in.read(chunk, sizeof(chunk)) || in.gcount() > 0)
		hash.update(chunk, static_cast<size_t>(in.gcount()));
	const Samurai::Crypto::Digest::HashValue& digest = hash.digest();
	return toHex(digest.getData(), digest.size()) == sha256;
}

QuickDC::Update::Installation QuickDC::Update::currentInstallation()
{
	Installation here;
#if defined(__linux__)
	/* Set by the AppImage runtime to the file it was started from. */
	if (const char* image = std::getenv("APPIMAGE")) here.appImage = image;
#elif defined(__APPLE__)
	char path[4096];
	uint32_t size = sizeof(path);
	if (_NSGetExecutablePath(path, &size) == 0)
	{
		/* .../QuickDC.app/Contents/MacOS/QuickDC */
		std::error_code ec;
		const fs::path executable = fs::canonical(path, ec);
		const fs::path bundle = executable.parent_path().parent_path().parent_path();
		if (!ec && bundle.extension() == ".app") here.bundle = bundle.string();
	}
#elif defined(_WIN32)
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
	if (length > 0 && length < MAX_PATH)
	{
		const fs::path executable(path);
		/* Only what the installer put there: it leaves its uninstaller beside the program. */
		std::error_code ec;
		if (fs::exists(executable.parent_path() / "unins000.exe", ec)) here.executable = executable.string();
	}
#endif
	return here;
}

#if defined(__linux__) || defined(__APPLE__)

namespace {

/*
 * Started and left to run: this process is on its way out. Without what an AppImage's
 * runtime set for this one, which points into a mount that goes with it.
 */
bool start(const char* const argv[])
{
	const char* appdir = std::getenv("APPDIR");
	const std::string mount = appdir ? appdir : "";

	std::vector<char*> env;
	for (char** each = environ; *each; ++each)
	{
		const std::string entry(*each);
		const std::string name = entry.substr(0, entry.find('='));
		if (name == "APPDIR" || name == "APPIMAGE" || name == "ARGV0" || name == "OWD") continue;
		if (!mount.empty() && entry.find(mount) != std::string::npos) continue;
		env.push_back(*each);
	}
	env.push_back(nullptr);

	pid_t pid = 0;
	return posix_spawn(&pid, argv[0], nullptr, nullptr, const_cast<char* const*>(argv), env.data()) == 0;
}

}

#endif

#if defined(__linux__)

bool QuickDC::Update::install(const Package& package, const Installation& here, std::string& why,
                              bool relaunch, const std::string& networkMode)
{
	if (here.appImage.empty())
	{
		why = "this is not running as an AppImage, so there is nothing to replace";
		return false;
	}

	/*
	 * Copied beside it and renamed over it, which is atomic and leaves the
	 * running process its own copy until it exits. A copy straight over it
	 * would change the file the process is reading its code from.
	 */
	const fs::path target(here.appImage);
	const fs::path staged = target.parent_path() / ("." + target.filename().string() + ".update");
	std::error_code ec;
	/* A link left there would be written through. */
	fs::remove(staged, ec);
	if (!ec) fs::copy_file(package.path, staged, ec);
	if (!ec) fs::permissions(staged, fs::perms::owner_read | fs::perms::owner_write, ec);
	if (!ec && !matches(staged.string(), package.size, package.sha256))
	{
		fs::remove(staged, ec);
		fs::remove(package.path, ec);
		why = NOT_THE_PACKAGE;
		return false;
	}
	if (!ec) fs::permissions(staged, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec
	                                 | fs::perms::others_read | fs::perms::others_exec, ec);
	if (!ec) fs::rename(staged, target, ec);
	if (ec)
	{
		std::error_code ignored;
		fs::remove(staged, ignored);
		why = "the AppImage at " + here.appImage + " could not be replaced: " + ec.message();
		return false;
	}

	fs::remove(package.path, ec);

	if (relaunch)
	{
		const bool mode = !networkMode.empty();
		const char* const again[] = {here.appImage.c_str(), mode ? "--network-mode" : nullptr,
		                             mode ? networkMode.c_str() : nullptr, nullptr};
		if (!start(again)) why = "the update is installed, but it could not be started";
	}
	return true;
}

#elif defined(__APPLE__)

namespace {

/* A program run to its end, with its exit status as the answer. */
bool run(const char* const argv[])
{
	pid_t pid = 0;
	if (posix_spawn(&pid, argv[0], nullptr, nullptr, const_cast<char* const*>(argv), environ) != 0)
		return false;
	int status = 0;
	if (waitpid(pid, &status, 0) != pid) return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

}

bool QuickDC::Update::install(const Package& package, const Installation& here, std::string& why,
                              bool relaunch, const std::string& networkMode)
{
	if (here.bundle.empty())
	{
		why = "this is not running from an application bundle, so there is nothing to replace";
		return false;
	}

	/*
	 * Unpacked beside the bundle, on the same volume, so that the swap is two
	 * renames: the old bundle aside, the new one into its place.
	 */
	const fs::path bundle(here.bundle);
	const fs::path parent = bundle.parent_path();
	const std::string tag = std::to_string(getpid());
	const fs::path staging = parent / (".QuickDC-update-" + tag);
	const fs::path archive = staging / "package.zip";
	const fs::path aside = parent / (".QuickDC-old-" + tag + ".app");

	std::error_code ec;
	fs::remove_all(staging, ec);
	fs::create_directory(staging, ec);
	if (!ec) fs::permissions(staging, fs::perms::owner_all, ec);
	if (!ec) fs::copy_file(package.path, archive, ec);
	if (ec)
	{
		why = "the update could not be copied beside " + here.bundle + ": " + ec.message();
		fs::remove_all(staging, ec);
		return false;
	}
	if (!matches(archive.string(), package.size, package.sha256))
	{
		fs::remove_all(staging, ec);
		fs::remove(package.path, ec);
		why = NOT_THE_PACKAGE;
		return false;
	}

	const std::string archive_path = archive.string();
	const std::string staging_path = staging.string();
	const char* const unpack[] = {"/usr/bin/ditto", "-x", "-k", archive_path.c_str(), staging_path.c_str(), nullptr};
	if (!run(unpack))
	{
		fs::remove_all(staging, ec);
		why = "the update could not be unpacked beside " + here.bundle;
		return false;
	}

	const fs::path fresh = staging / bundle.filename();
	if (!fs::is_directory(fresh / "Contents" / "MacOS", ec))
	{
		fs::remove_all(staging, ec);
		why = "the update holds no " + bundle.filename().string();
		return false;
	}

	fs::rename(bundle, aside, ec);
	if (ec)
	{
		why = "the application at " + here.bundle + " could not be moved aside: " + ec.message();
		std::error_code ignored;
		fs::remove_all(staging, ignored);
		return false;
	}

	fs::rename(fresh, bundle, ec);
	if (ec)
	{
		/* Put back what was there, so a failed update leaves a working program. */
		std::error_code ignored;
		fs::rename(aside, bundle, ignored);
		fs::remove_all(staging, ignored);
		why = "the new application could not be moved into place: " + ec.message();
		return false;
	}

	std::error_code ignored;
	fs::remove_all(aside, ignored);
	fs::remove_all(staging, ignored);
	fs::remove(package.path, ignored);

	if (relaunch)
	{
		/* -n: this instance is still running, and open would otherwise bring it forward. */
		const bool mode = !networkMode.empty();
		const char* const again[] = {"/usr/bin/open", "-n", here.bundle.c_str(), mode ? "--args" : nullptr,
		                             mode ? "--network-mode" : nullptr, mode ? networkMode.c_str() : nullptr, nullptr};
		if (!start(again)) why = "the update is installed, but it could not be started";
	}
	return true;
}

#elif defined(_WIN32)

bool QuickDC::Update::install(const Package& package, const Installation& here, std::string& why,
                              bool relaunch, const std::string& networkMode)
{
	if (here.executable.empty())
	{
		why = "this was not installed by the installer, so there is nothing to replace";
		return false;
	}

	/*
	 * The same kind of installation as the one being replaced: one under
	 * Program Files was made for every user, and replacing it asks for the rights
	 * that takes; anything else was made for this user alone.
	 */
	const fs::path directory = fs::path(here.executable).parent_path();
	bool everyone = false;
	PWSTR programs = nullptr;
	if (SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programs) == S_OK)
	{
		const std::wstring root = fs::path(programs).lexically_normal().wstring();
		const std::wstring here_dir = directory.lexically_normal().wstring();
		everyone = _wcsnicmp(here_dir.c_str(), root.c_str(), root.size()) == 0;
	}
	CoTaskMemFree(programs);

	/* Held open against writing and renaming from before it is checked until it has been started. */
	const HANDLE guard = CreateFileW(fs::path(package.path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
	                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (guard == INVALID_HANDLE_VALUE || !matches(package.path, package.size, package.sha256))
	{
		if (guard != INVALID_HANDLE_VALUE) CloseHandle(guard);
		why = NOT_THE_PACKAGE;
		return false;
	}

	std::wstring command = L"\"" + fs::path(package.path).wstring() + L"\""
		L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /NORESTARTAPPLICATIONS"
		+ std::wstring(everyone ? L" /ALLUSERS" : L" /CURRENTUSER")
		+ L" /DIR=\"" + directory.wstring() + L"\""
		+ std::wstring(relaunch ? L" /RELAUNCH=1" : L"")
		+ (relaunch && !networkMode.empty() ? L" /NETWORKMODE=" + std::wstring(networkMode.begin(), networkMode.end()) : std::wstring());

	STARTUPINFOW startup {};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process {};
	const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
	                    DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &process);
	const DWORD error = started ? 0 : GetLastError();
	CloseHandle(guard);
	if (!started)
	{
		why = "the installer could not be started (error " + std::to_string(error) + ")";
		return false;
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return true;
}

#else

bool QuickDC::Update::install(const Package&, const Installation&, std::string& why, bool, const std::string&)
{
	why = "this platform has no packages to update from";
	return false;
}

#endif
