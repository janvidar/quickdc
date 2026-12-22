#include "common.h"
#include "chat/chatmedia.h"
#include "network/adc/adcbbs.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const Exact in(d, n);
	const std::string_view text = in.text();
	QuickDC::readMagnet(text);
	QuickDC::attachmentsIn(text);
	return 0;
}
