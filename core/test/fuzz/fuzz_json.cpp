#include "common.h"
#include <samurai/io/json.h>
#include "update/feed.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const Exact in(d, n);
	const std::string_view text = in.text();
	Samurai::IO::JsonDocument doc;
	doc.parse(text);
	std::string why;
	if (auto feed = QuickDC::Update::parseFeed(text, why))
	{
		QuickDC::Update::signedText(*feed);
		QuickDC::Update::feedJson(*feed);
	}
	return 0;
}
