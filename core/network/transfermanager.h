/*
 * Copyright (C) 2001-2008 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TRANSFERMANAGER_H
#define HAVE_QUICKDC_TRANSFERMANAGER_H

#include "quickdc.h"
#include <samurai/timer.h>
#include <chrono>
#include <memory>
#include <optional>
#include "api/subscription.h"

namespace QuickDC {

class Transfer;

/**
 * Implement this and register it with TransferManager::addListener() to be
 * told about transfers as they come and go. Intended for user interfaces.
 *
 * The bodies are empty rather than pure so that a listener only has to
 * override the events it cares about.
 */
class TransferListener {
	public:
		virtual ~TransferListener() { }

		/**
		 * Transfer was started.
		 * Emitted once.
		 */
		virtual void EventTransferStarted(Transfer*) { }

		/**
		 * Transfer was stopped. Because the connection
		 * was closed, or this was requested via protocol.
		 */
		virtual void EventTransferStopped(Transfer*) { }

		/**
		 * Transfer was stopped due to an unexpected error.
		 */
		virtual void EventTransferError(Transfer*) { }

		/**
		 * Transfer completed.
		 */
		virtual void EventTransferFinished(Transfer*) { }

		/**
		 * Transfer progress update.
		 */
		virtual void EventTransferProgress(Transfer*) { }
};

/**
 * The transfer manager, will coordinate all transfers,
 * limit transfer rates, and interface with the user interface.
 */
class TransferManager
	: public Samurai::MessageListener
	, public Samurai::TimerListener
{
	public:
		explicit TransferManager(Samurai::EventLoop& loop);
		virtual ~TransferManager();

		TransferManager(const TransferManager&) = delete;
		TransferManager& operator=(const TransferManager&) = delete;
		
	public:
		void add(Transfer*);
		void remove(Transfer*);

		/** Ends when the returned subscription is destroyed. */
		Subscription subscribe(TransferListener*);

		/** Listeners are not owned; remove them before they are destroyed. */
		void addListener(TransferListener*);
		void removeListener(TransferListener*);

		void onTransferStarted(Transfer*);
		void onTransferStopped(Transfer*);
		void onTransferError(Transfer*);
		void onTransferFinished(Transfer*);
		
		size_t size();
		
		size_t countUploads();

		/**
		 * How many more uploads 'configured' slots would take now, as the upload
		 * side decides it; nothing to say for a configuration of no limit.
		 */
		std::optional<size_t> freeUploadSlots(int configured);
		
		/** Bytes a second for all uploads together, and all downloads; 0 for no limit. */
		void setLimits(size_t upload, size_t download);
		size_t uploadLimit() const { return budgets[0].rate; }
		size_t downloadLimit() const { return budgets[1].rate; }

		/**
		 * How many of 'wanted' bytes 'transfer' may move now: all of them without a
		 * limit, otherwise its share of what the limit has left. Nothing pauses its
		 * socket in that direction until there is more; report what was moved with
		 * spent().
		 */
		size_t allow(Transfer* transfer, size_t wanted);
		void spent(Transfer* transfer, size_t bytes);

		/**
		 * Process transfer jobs.
		 */
		void process();
		
		/* Built-in iterators */
		Transfer* first();
		Transfer* next();
	
	protected:
		bool EventMessage(const Samurai::Message*) override;
		void EventTimeout(Samurai::Timer*) override;

	private:
		using Clock = std::chrono::steady_clock;

		struct Budget {
			size_t rate = 0;
			double left = 0;
			Clock::time_point filled{};
		};

		Budget& budgetOf(const Transfer* transfer);
		void refill(Budget& budget);
		void pause(Transfer* transfer);
		void resume();

		Samurai::EventLoop& loop;

		/* Uploads, then downloads. */
		Budget budgets[2];

		/* Paused for want of budget, until 'wake' fires. */
		std::vector<Transfer*> paused;
		std::unique_ptr<Samurai::Timer> wake;
	
	protected:
		std::vector<Transfer*> transfers;
		std::vector<Transfer*> pendingRemove;
		std::vector<Transfer*>::iterator transferIterator;
		ListenerList<TransferListener> listeners;
};

}

#endif // HAVE_QUICKDC_TRANSFERMANAGER_H
