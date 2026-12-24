/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_CHATSTATE_H
#define HAVE_QUICKDC_CHATSTATE_H

namespace QuickDC {

/** What somebody is doing in a conversation, as ADC's TYPE extension tells it. */
enum class ChatState {
	Gone,      /**<< Closed it, or minimised the window. */
	Inactive,  /**<< Looking at something else. */
	Paused,    /**<< Stopped typing, with something still written. */
	Active,    /**<< Reading, with nothing written. */
	Composing  /**<< Typing. */
};

}

#endif // HAVE_QUICKDC_CHATSTATE_H
