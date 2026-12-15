/*
 * Copyright (C) 2001-2007 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_ADCCID_H
#define HAVE_QUICKDC_ADCCID_H

#include "quickdc.h"
#include "network/adc/adccommon.h"

#include <string>
#include <string_view>

namespace QuickDC { class Preferences; }

namespace ADC {


class CID {
	public:
		/** With the identity of the mode in force, Tor's or the other. */
		explicit CID(QuickDC::Preferences& config);

		virtual ~CID();

		/**
		 * @return the client ID, or null when this client has no identity -
		 *         which happens only if none could be generated securely.
		 *         Owned by the CID and valid for as long as it is, though after
		 *         use() it may no longer be the one in use.
		 */
		const char* getCID() const {
			return active->cid.empty() ? 0 : active->cid.c_str();
		}

		/** The private ID behind getCID(), with the same contract. */
		const char* getPID() const {
			return active->pid.empty() ? 0 : active->pid.c_str();
		}

		/**
		 * Take on Tor mode's identity, or leave it for the other.
		 *
		 * Two identities, each made once and kept, so that a hub knows a user as
		 * before within one mode and nobody can tie the two together. [User]
		 * Client ID is written with the one now in use.
		 */
		void use(bool tor);
		bool usingTor() const { return active == &onion; }

		static bool verify(const char* cid);

		static bool verifyCIDandPID(const char* cid, const char* pid);


	private:
		/*
		 * Both are 39 base32 characters when there is an identity at all, so an
		 * empty one is no identity rather than a short one.
		 */
		struct Identity {
			std::string cid;
			std::string pid;
		};

		static void generate(Identity& into);
		bool load(Identity& into, const char* key);
		bool store(const Identity& from, const char* key);

	protected:
		QuickDC::Preferences& config;
		Identity clear;
		Identity onion;
		Identity* active = &clear;
};

class SID {
	public:
		/**
		 * NOTE: the answer lives in one buffer per thread, so it is only good
		 * until the next call on that thread.
		 */
		static const char* toString(sid_t);
		static sid_t       fromString(const char*);
};



}

#endif // HAVE_QUICKDC_ADCCID_H
