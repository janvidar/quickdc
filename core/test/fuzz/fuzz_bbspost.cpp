#include "common.h"
#include "network/adc/adcbbs.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const Exact in(d, n);
	QuickDC::Post post;
	if (ADC::parsePost(in.bytes.get(), n, post))
	{
		const std::string header = ADC::writePostHeader(post);
		QuickDC::Post again; ADC::parsePost(header.data(), header.size(), again);
	}
	return 0;
}
