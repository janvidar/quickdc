/*
 * A peer talking to our NMDC client session. First byte, bit 0: past the handshake,
 * bit 1: its key accepted. Lines as in fuzz_nmdc_hub.
 */
#include "common.h"
#include "network/dc/hubsession.h"
#include "network/dc/clientsession.h"
#include "network/dc/dccommandproxy.h"
#include "network/dc/lock.h"
#include "network/transfermanager.h"
#include "network/transfer.h"
#include "share/sharemanager.h"

static Quiet quiet;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	if (n < 1) return 0;
	static Samurai::IO::Net::URL* url = new Samurai::IO::Net::URL("dchub://127.0.0.1:4111");
	static QuickDC::Hub* ui = new QuickDC::Hub(*theCore(), &quiet, url);
	static const bool lists = [] { theCore()->shares->createFileLists(false); return true; }();
	(void) lists;

	auto hub = std::make_unique<DC::HubSession>(ui, &quiet, url);
	for (const std::string line : { "$Lock EXTENDEDPROTOCOLABCABCABCABCABC Pk=T", "$Hello QuickDC",
			"$MyINFO $ALL QuickDC $ $DSL\x01$$0$", "$MyINFO $ALL peernick $ $DSL\x01$$0$" })
		hub->proxy->invoke(line.c_str(), line.size());

	Pair pair;
	{
		hub->expectPeer("peernick");
		auto session = std::make_unique<DC::ClientSession>(*theCore(), pair.sock, hub.get());
		const auto say = [&](const std::string& line) {
			if (session->proxy->closed) return false;
			session->proxy->invoke(line.c_str(), line.size());
			for (int i = 0; i < 4 && session->transfer; i++) session->transfer->exec();
			pair.drain();
			theCore()->transfers->process();
			return true;
		};
		if (d[0] & 1)
		{
			say("$MyNick peernick");
			say("$Lock EXTENDEDPROTOCOLABCABCABCABCABC Pk=T");
			say("$Supports ADCGet TTHF CHUNK ");
			say("$Direction Download 12345");
			if (d[0] & 2) session->onKey(session->my_key.c_str());
		}
		eachLine(d, n, say);
	}
	hub.reset();
	theCore()->loop().messages().process();
	theCore()->loop().timers().process();
	return 0;
}
