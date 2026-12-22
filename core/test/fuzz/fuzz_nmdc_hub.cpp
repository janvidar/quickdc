/*
 * A hub talking to our NMDC hub session. First byte, bit 0: logged in already. A
 * line here is what '|' ends on the wire, so that an input can be read.
 */
#include "common.h"
#include "network/dc/hubsession.h"
#include "network/dc/dccommandproxy.h"

static Quiet quiet;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	static Samurai::IO::Net::URL* url = new Samurai::IO::Net::URL("dchub://127.0.0.1:4111");
	static QuickDC::Hub* ui = new QuickDC::Hub(*theCore(), &quiet, url);

	auto hub = std::make_unique<DC::HubSession>(ui, &quiet, url);
	const auto say = [&](const std::string& line) {
		if (hub->proxy->closed) return false;
		hub->proxy->invoke(line.c_str(), line.size());
		return true;
	};
	if (d[0] & 1)
	{
		say("$Lock EXTENDEDPROTOCOLABCABCABCABCABC Pk=T");
		say("$Hello QuickDC");
		say("$MyINFO $ALL QuickDC $ $DSL\x01$$0$");
		say("$MyINFO $ALL bob <++ V:0.7,M:A,H:1/0/0,S:3>$ $DSL\x01$b@c$12$");
	}
	eachLine(d, n, say);

	hub.reset();
	theCore()->loop().messages().process();
	return 0;
}
