#include "common.h"
#include "network/adc/parser.h"
#include "network/adc/adcbbs.h"
#include "network/adc/cid.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const Exact in(d, n);
	ADC::Command c;
	if (!ADC::Parser::parse(in.bytes.get(), n, c)) return 0;
	for (size_t i = 0; i <= c.countArguments(); i++) c.getArgument(i);
	for (const char* name : { "TS", "NI", "I4", "ID", "TO", "KP" })
	{
		c.getArgument(name, 2);
		c.haveArgument(name, 2, 1);
	}
	ADC::Command copy(&c);
	c.resetCache();
	assert(std::string(c.getRawCommand(), c.getSize()) == std::string(copy.getRawCommand(), copy.getSize()));
	QuickDC::Board board;
	ADC::readBoard(&c, board);
	QuickDC::BoardEntry entry;
	ADC::readEntry(&c, entry);
	copy.removeArgument("TS", 2);
	if (c.getSourceID()) ADC::SID::fromString(c.getSourceID());
	return 0;
}
