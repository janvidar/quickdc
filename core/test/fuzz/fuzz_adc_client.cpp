/* A hub talking to our ADC hub session. First byte, bit 0: logged in already. */
#include "common.h"
#include "network/adc/cid.h"
#include "network/adc/adccommandproxy.h"
#include "network/adc/client/adchubsession.h"

static Quiet quiet;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	static Samurai::IO::Net::URL* url = new Samurai::IO::Net::URL("adc://127.0.0.1:4111");
	static QuickDC::Hub* ui = new QuickDC::Hub(*theCore(), &quiet, url);

	auto hub = std::make_unique<ADC::HubSession>(ui, &quiet, url, false);
	const auto say = [&](const std::string& line) { hub->proxy->invoke(line.c_str(), line.size()); return true; };
	if (d[0] & 1)
	{
		hub->userState = QuickDC::HubSession::StateProtocol;
		say("ISUP ADBASE ADTIGR ADBBS0 ADHIS0 ADRT10");
		say("ISID AAAB");
		say("IINF NIhub");
		say("BINF AAAC NIbob ID2OAQNIXGXYDKKV5VMUWQJMEYEFQ64QPULDCLPTI I4127.0.0.1 U41 SUTCP4,UDP4,BBS0");
		say(std::string("BINF AAAB NIQuickDC ID") + theCore()->identity->getCID());
		say("IBBD general DEx EN3 TS5 PM15");
	}
	eachLine(d, n, say);

	hub.reset();
	theCore()->loop().messages().process();
	return 0;
}
