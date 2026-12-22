/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include "update/updater.h"
#include "update/keys.h"
#include "update/install.h"
#include "update/version.h"

#include "config/preferences.h"
#include "config/settings.h"
#include "network/webproxy.h"

#include <samurai/crypto/digest/sha.h>
#include <samurai/io/net/url.h>
#include <samurai/util/random.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>

#ifndef QUICKDC_UPDATE_CHANNEL
#define QUICKDC_UPDATE_CHANNEL ""
#endif

namespace {

using Why = QuickDC::Api::Events::UpdateFailed::Why;

/* Between three and ten minutes after start: after the start has settled, and
   spread so that a release does not have every client ask at once. */
constexpr int FIRST_CHECK_MIN_S = 3 * 60;
constexpr int FIRST_CHECK_MAX_S = 10 * 60;

/* Then about daily, give or take an hour. */
constexpr int DAILY_S = 24 * 60 * 60;
constexpr int JITTER_S = 60 * 60;

Samurai::IO::Net::HTTP::Client::Options fetchOptions(bool package)
{
	Samurai::IO::Net::HTTP::Client::Options options;
	options.userAgent = PRODUCT "/" VERSION;
	options.maxRedirects = 5;
	if (package)
	{
		options.timeout = std::chrono::minutes(20);
		options.limits.maxBody = QUICKDC_UPDATE_MAX_PACKAGE;
		options.limits.maxChunkSize = QUICKDC_UPDATE_MAX_PACKAGE;
	}
	else
	{
		options.timeout = std::chrono::seconds(60);
		options.limits.maxBody = QUICKDC_UPDATE_MAX_FEED;
		options.limits.maxChunkSize = QUICKDC_UPDATE_MAX_FEED;
	}
	return options;
}

bool loopbackHost(const std::string& host)
{
	return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "[::1]";
}

/* Only these may be written into a file name. */
bool plainVersion(const std::string& version)
{
	return !version.empty() && version.find_first_not_of(
		"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.~+-") == std::string::npos;
}

std::string sha256Of(const std::string& bytes)
{
	Samurai::Crypto::Digest::Sha256 hash;
	hash.update(bytes.data(), bytes.size());
	const Samurai::Crypto::Digest::HashValue& digest = hash.digest();
	return QuickDC::Update::toHex(digest.getData(), digest.size());
}

}

const char* QuickDC::Update::platformName()
{
#if defined(__linux__) && defined(__x86_64__)
	return "linux-x86_64";
#elif defined(__APPLE__)
	return "macos-universal";
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return "windows-x86_64";
#else
	return "";
#endif
}

const char* QuickDC::Update::buildChannel()
{
	return QUICKDC_UPDATE_CHANNEL;
}

QuickDC::Update::Updater::Updater(Samurai::EventLoop& loop_, const Preferences& config_, std::string home_,
                                  std::string running_, Publish publish_)
	: loop(loop_)
	, config(config_)
	, home(std::move(home_))
	, running(std::move(running_))
	, publish(std::move(publish_))
{
	if (home.empty()) return;
	schedule(std::chrono::seconds(Samurai::Util::pseudoRandom(FIRST_CHECK_MIN_S, FIRST_CHECK_MAX_S)));
}

QuickDC::Update::Updater::~Updater() = default;

std::string QuickDC::Update::Updater::directory() const
{
	return home.empty() ? std::string() : home + "/updates";
}

void QuickDC::Update::Updater::check()
{
	begin(true);
}

void QuickDC::Update::Updater::resume()
{
	if (!held) return;
	held = false;
	begin(false);
}

void QuickDC::Update::Updater::schedule(std::chrono::milliseconds after)
{
	/* Kept alive a while: this runs from inside the timer's own callback. */
	retiredTimer = std::move(timer);
	timer = std::make_unique<Samurai::Timer>(loop, static_cast<Samurai::TimerListener*>(this), after, true);
}

void QuickDC::Update::Updater::EventTimeout(Samurai::Timer*)
{
	begin(false);
}

void QuickDC::Update::Updater::begin(bool asked)
{
	/* A check already under way will be reported, so asking again says nothing. */
	if (stage != Stage::Idle) return;

	const auto quiet = [&](Why why, const char* reason) {
		if (asked) publish(Api::Events::UpdateFailed{why, reason});
		finish();
	};

	if (home.empty()) return quiet(Why::Storage, "this core has no home to keep an update in");
	if (!Settings::read(config, Settings::UpdatesEnabled)) return quiet(Why::Disabled, "updates are turned off");

	channel = Settings::read(config, Settings::UpdateChannel);
	if (channel.empty()) channel = buildChannel();
	if (channel.empty()) return quiet(Why::NoChannel, "this build was not packaged for a channel");

	if (!*platformName())
	{
		/* Not a failure of any one check, so not something to repeat daily either. */
		if (asked) publish(Api::Events::UpdateFailed{Why::NoPlatform, "there are no packages for this platform"});
		return;
	}

	if (!channelKeys(channel))
	{
		fail(Why::NoKey, "the " + channel + " channel has no key to check a feed with");
		return;
	}

	std::string base = Settings::read(config, Settings::UpdateFeed);
	while (!base.empty() && base.back() == '/') base.pop_back();
	feedDirectory = base + "/" + channel + "/";
	const std::string url = feedDirectory + platformName() + ".json";

	if (!allowed(url))
	{
		fail(Why::Invalid, refusal("the feed", url));
		return;
	}

	const Samurai::IO::Net::URL parsed(url);
	if (!parsed.isValid())
	{
		fail(Why::Invalid, "the feed address " + url + " is not a URL");
		return;
	}

	/* Not a failure to wait a day over: asked again as soon as Tor has connected. */
	if (webWaits(config))
	{
		held = true;
		if (asked) publish(Api::Events::UpdateFailed{Why::Unreachable, webProxyUnusable(config)});
		return;
	}

	QDBG("Asking %s for an update", url.c_str());
	stage = Stage::Feed;
	offer.reset();
	fetch(fetchOptions(false), parsed);
}

void QuickDC::Update::Updater::fetch(Samurai::IO::Net::HTTP::Client::Options options,
                                     const Samurai::IO::Net::URL& url)
{
	options.proxy = webProxy(config);
	if (!options.proxy)
	{
		fail(Why::Unreachable, webProxyUnusable(config));
		return;
	}

	/* Kept alive a while: the package is asked for from inside the feed's callback. */
	retiredClient = std::move(client);
	client = std::make_unique<Samurai::IO::Net::HTTP::Client>(
		loop, static_cast<Samurai::IO::Net::HTTP::RequestEventHandler*>(this), options);
	client->get(url);
}

std::string QuickDC::Update::Updater::refusal(const char* what, const std::string& url) const
{
	if (channel == "test")
		return std::string(what) + " at " + url + " is not on the loopback, the only place the test key is trusted from";
	return std::string(what) + " at " + url + " is not https";
}

bool QuickDC::Update::Updater::allowed(const std::string& url) const
{
	const Samurai::IO::Net::URL parsed(url);
	if (!parsed.isValid()) return false;

	/* The test key's private half is public, so only something already on this machine may use it. */
	if (channel == "test") return loopbackHost(parsed.getHostname());
	return parsed.getScheme() == "https";
}

void QuickDC::Update::Updater::fail(Why why, std::string reason)
{
	QERR("Update: %s", reason.c_str());
	publish(Api::Events::UpdateFailed{why, std::move(reason)});
	finish();
}

void QuickDC::Update::Updater::finish()
{
	stage = Stage::Idle;
	schedule(std::chrono::seconds(DAILY_S + Samurai::Util::pseudoRandom(-JITTER_S, JITTER_S)));
}

void QuickDC::Update::Updater::EventHttpResponse(Samurai::IO::Net::HTTP::Client*,
                                                 const Samurai::IO::Net::HTTP::Response& response)
{
	const int code = response.getStatusCode();
	if (code != 200)
	{
		fail(Why::Unreachable, std::string(stage == Stage::Feed ? "the feed" : "the package")
			+ " answered " + std::to_string(code));
		return;
	}

	if (stage == Stage::Feed) feedArrived(response.getBody());
	else if (stage == Stage::Package) packageArrived(response.getBody());
}

void QuickDC::Update::Updater::EventHttpError(Samurai::IO::Net::HTTP::Client*,
                                              Samurai::IO::Net::HTTP::Status, const char* msg)
{
	fail(Why::Unreachable, std::string(stage == Stage::Feed ? "the feed" : "the package")
		+ " could not be fetched: " + (msg && *msg ? msg : "the connection failed"));
}

void QuickDC::Update::Updater::feedArrived(const std::string& body)
{
	std::string why;
	std::optional<Feed> feed = parseFeed(body, why);
	if (!feed)
	{
		fail(Why::Invalid, why);
		return;
	}

	/* Verified before anything in it is believed, the channel and platform included. */
	const std::optional<ChannelKeys> keys = channelKeys(channel);
	if (keys && keys->mldsa && !feed->mldsa)
	{
		fail(Why::BadSignature, "the feed has no ML-DSA-87 signature, which every " + channel + " feed needs");
		return;
	}
	if (keys && keys->mldsa && !Samurai::Crypto::mlDsa87Available())
	{
		fail(Why::BadSignature, "the " + channel + " channel's feeds are signed with ML-DSA-87, which this build cannot check");
		return;
	}
	if (!keys || !verifyFeed(*feed, *keys))
	{
		fail(Why::BadSignature, "the feed's signatures do not verify against the " + channel + " keys");
		return;
	}

	if (feed->channel != channel || feed->platform != platformName())
	{
		fail(Why::WrongFeed, "the feed is for " + feed->channel + " on " + feed->platform
			+ ", not " + channel + " on " + platformName());
		return;
	}

	const std::optional<Version> offered = parseVersion(feed->version);
	const std::optional<Version> current = parseVersion(running);
	if (!offered || !plainVersion(feed->version))
	{
		fail(Why::Invalid, "the feed offers '" + feed->version + "', which is not a version");
		return;
	}

	const std::optional<Version> highest = highestSeen();
	if (highest && isNewer(*highest, *offered))
	{
		fail(Why::Older, "the feed offers " + feed->version + ", which is older than it has offered before");
		return;
	}
	if (!highest || isNewer(*offered, *highest)) rememberSeen(feed->version);

	if (current && !isNewer(*offered, *current))
	{
		/* Whatever was kept has been installed by now, or been overtaken. */
		sweep(std::string());
		publish(Api::Events::UpdateCurrent{running, feed->version});
		finish();
		return;
	}

	const std::string where = packageUrl(feed->url);
	if (where.empty())
	{
		fail(Why::Invalid, "the feed names its package as '" + feed->url + "', which is not a place to fetch it");
		return;
	}

	const std::string path = packagePath(*feed, where);
	if (path.empty())
	{
		fail(Why::Invalid, "the feed names a package of a kind this platform does not install");
		return;
	}

	if (!allowed(where))
	{
		fail(Why::Invalid, refusal("the package", where));
		return;
	}

	if (matches(path, feed->size, feed->sha256))
	{
		publish(Api::Events::UpdateReady{feed->version, path, feed->size, feed->sha256});
		finish();
		return;
	}

	const Samurai::IO::Net::URL parsed(where);
	if (!parsed.isValid())
	{
		fail(Why::Invalid, "the package address " + where + " is not a URL");
		return;
	}

	publish(Api::Events::UpdateAvailable{feed->version});
	offer = std::move(feed);
	offerPath = path;
	stage = Stage::Package;
	fetch(fetchOptions(true), parsed);
}

void QuickDC::Update::Updater::packageArrived(const std::string& body)
{
	const Feed& feed = *offer;

	if (body.size() != feed.size)
	{
		fail(Why::Integrity, "the package is " + std::to_string(body.size()) + " bytes, not the "
			+ std::to_string(feed.size) + " the feed signed for");
		return;
	}

	if (sha256Of(body) != feed.sha256)
	{
		fail(Why::Integrity, "the package's SHA-256 is not the one the feed signed for");
		return;
	}

	const std::string path = offerPath;
	const std::string partial = path + ".partial";
	std::error_code ec;
	std::filesystem::create_directories(directory(), ec);
	std::filesystem::permissions(directory(), std::filesystem::perms::owner_all, ec);
	std::filesystem::remove(partial, ec);

	{
		std::ofstream out(partial, std::ios::binary | std::ios::trunc);
		out.write(body.data(), static_cast<std::streamsize>(body.size()));
		out.close();
		if (!out)
		{
			std::filesystem::remove(partial, ec);
			fail(Why::Storage, "the package could not be written to " + directory());
			return;
		}
	}

	std::filesystem::rename(partial, path, ec);
	if (ec)
	{
		std::filesystem::remove(partial, ec);
		fail(Why::Storage, "the package could not be kept as " + path);
		return;
	}

	sweep(path);
	publish(Api::Events::UpdateReady{feed.version, path, feed.size, feed.sha256});
	finish();
}

std::string QuickDC::Update::Updater::packageUrl(const std::string& named) const
{
	if (named.find("://") != std::string::npos) return named;

	/* Beside the feed, or below it: never above it, and never another host's. */
	if (named.empty() || named[0] == '/' || named.find('\\') != std::string::npos) return std::string();
	size_t start = 0;
	while (start <= named.size())
	{
		const size_t end = std::min(named.find('/', start), named.size());
		const std::string part = named.substr(start, end - start);
		if (part.empty() || part == "." || part == "..") return std::string();
		start = end + 1;
	}
	return feedDirectory + named;
}

std::string QuickDC::Update::Updater::packagePath(const Feed& feed, const std::string& url) const
{
	const std::string file = Samurai::IO::Net::URL(url).getPath();
	std::string kind;
	for (const char* known : {".AppImage", ".exe", ".zip"})
	{
		const std::string suffix = known;
		if (file.size() >= suffix.size() && file.compare(file.size() - suffix.size(), suffix.size(), suffix) == 0)
			kind = suffix;
	}

#if defined(__linux__)
	const char* expected = ".AppImage";
#elif defined(__APPLE__)
	const char* expected = ".zip";
#else
	const char* expected = ".exe";
#endif
	if (kind != expected || !plainVersion(feed.version)) return std::string();
	return directory() + "/QuickDC-" + feed.version + "-" + feed.platform + kind;
}

std::string QuickDC::Update::Updater::seenPath() const
{
	return home + "/update-seen-" + channel;
}

std::optional<QuickDC::Update::Version> QuickDC::Update::Updater::highestSeen() const
{
	std::string version;
	std::ifstream in(seenPath());
	if (!std::getline(in, version)) return std::nullopt;
	return parseVersion(version);
}

void QuickDC::Update::Updater::rememberSeen(const std::string& version) const
{
	std::ofstream out(seenPath(), std::ios::trunc);
	out << version << '\n';
	if (!out.flush()) QERR("Update: %s could not be written", seenPath().c_str());
}

void QuickDC::Update::Updater::sweep(const std::string& keep) const
{
	std::error_code ec;
	for (const auto& entry : std::filesystem::directory_iterator(directory(), ec))
	{
		if (entry.path() == std::filesystem::path(keep)) continue;
		std::error_code ignored;
		std::filesystem::remove(entry.path(), ignored);
	}
}
