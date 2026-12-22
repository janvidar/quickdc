/* A peer talking to our ADC client session. First byte, bit 0: past the handshake, bit 1: we expect its token. */
#include "common.h"
#include "network/adc/cid.h"
#include "network/adc/adccommandproxy.h"
#include "network/adc/client/adcclientsession.h"
#include "network/transfermanager.h"
#include "share/sharemanager.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	static const char* cid = "2OAQNIXGXYDKKV5VMUWQJMEYEFQ64QPULDCLPTI";
	static const bool lists = [] { theCore()->shares->createFileLists(false); return true; }();
	(void) lists;

	Pair pair;
	{
		auto* grant = new QuickDC::Clearance(QuickDC::Clearance::AuthorizedUser, QuickDC::Clearance::ADC, 0, cid, "tok");
		theCore()->securityManager->grant(grant);
		const char* const none = nullptr;
		auto session = std::make_unique<ADC::ClientSession>(*theCore(), pair.sock, nullptr,
			(d[0] & 2) ? "tok" : none, none, false, none);

		const auto say = [&](const std::string& line) {
			if (!session->socket) return false;
			session->proxy->invoke(line.c_str(), line.size());
			theCore()->transfers->process();
			pair.drain();
			return true;
		};
		if (d[0] & 1)
		{
			say("CSUP ADBASE ADTIGR ADBZIP ADZLIG");
			say(std::string("CINF ID") + cid + " TOtok");
		}
		eachLine(d, n, say);

		session.reset();
		theCore()->securityManager->revoke(grant);
	}
	theCore()->loop().messages().process();
	return 0;
}
