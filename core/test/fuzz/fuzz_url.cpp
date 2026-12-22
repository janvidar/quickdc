/* An address, and after a line break one relative to it. */
#include "common.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const std::string text(reinterpret_cast<const char*>(d), n);
	const size_t cut = std::min(text.find('\n'), n);

	const Samurai::IO::Net::URL url(text.substr(0, cut));
	url.getHostname();
	url.getEffectivePort();
	url.getZoneId();
	url.getHost().toString();
	const Samurai::IO::Net::URL again(url.toString());

	if (cut < n)
	{
		const auto target = url.resolve(std::string_view(text).substr(cut + 1));
		target.toString();
		target.getHostname();
	}
	return 0;
}
