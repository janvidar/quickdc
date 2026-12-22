/*
 * Two clients on the local hub. First byte, bit 0: both logged in already, bit 1:
 * the first an administrator. A line begins with who says it, 'b' or anything else.
 */
#include "common.h"
#include "network/adc/cid.h"
#include "network/adc/adccommandproxy.h"
#include "network/adc/adccommon.h"
#include "network/adc/server/hub.h"
#include "network/adc/server/user.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	static const std::string home = [] {
		theCore()->config->setString("Local hub board general", "Title", "x");
		return scratch("hub");
	}();

	Pair a, b;
	{
		ADC::LocalHub::Hub hub(theCore()->loop(), *theCore()->config, home);
		hub.enabled = true;
		hub.onConnected(a.sock, false);
		hub.onConnected(b.sock, false);

		/* Looked up afresh each time: a line may end either session. */
		const auto say = [&](const Pair& who, const std::string& line) {
			if (auto* user = hub.lookupUser(who.sock.get())) user->proxy->invoke(line.c_str(), line.size());
			a.drain();
			b.drain();
		};
		const auto login = [&](const Pair& who, const std::string& inf) {
			say(who, "HSUP ADBASE ADTIGR ADBBS0 ADHIS0");
			if (auto* user = hub.lookupUser(who.sock.get()))
				say(who, std::string("BINF ") + ADC::SID::toString(user->sid) + inf);
		};
		if (d[0] & 1)
		{
			login(a, " ID2OAQNIXGXYDKKV5VMUWQJMEYEFQ64QPULDCLPTI PDAEAQCAIBAEAQCAIBAEAQCAIBAEAQCAIBAEAQCAI NIalice SUTCP4,NAT0");
			login(b, " IDAFUZAFTMCBTPYNKXXS5K5XZCIFYWTHMZJOQE3RY PDAIBAEAQCAIBAEAQCAIBAEAQCAIBAEAQCAIBAEAQ NIbob");
			if (auto* alice = hub.lookupUser(a.sock.get()); alice && (d[0] & 2))
				alice->credentials = ADC::LocalHub::Cred_Admin;
		}
		eachLine(d, n, [&](const std::string& line) {
			if (line.size() > 1) say(line[0] == 'b' ? b : a, line.substr(1));
			theCore()->loop().messages().process();
			return true;
		});
	}
	theCore()->loop().messages().process();
	return 0;
}
