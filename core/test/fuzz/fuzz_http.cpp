/* A response read whole, and again in pieces of the size the first byte says. */
#include "common.h"
#include <samurai/io/net/http/response.h>

using Parser = Samurai::IO::Net::HTTP::ResponseParser;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	const size_t step = 1 + d[0] % 64;
	const char* text = reinterpret_cast<const char*>(d) + 1;
	n--;

	{
		Samurai::IO::Buffer in;
		in.append(text, n);
		Parser parser;
		if (parser.parse(in) == Parser::Result::NeedMore) parser.finish();
	}

	Samurai::IO::Buffer in;
	Parser parser;
	Parser::Result result = Parser::Result::NeedMore;
	for (size_t at = 0; at < n && result == Parser::Result::NeedMore; at += step)
	{
		in.append(text + at, std::min(step, n - at));
		result = parser.parse(in);
	}
	if (result == Parser::Result::NeedMore) parser.finish();
	return 0;
}
