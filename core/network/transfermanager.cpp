/*
 * Copyright (C) 2001-2008 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "debug/dbg.h"
#include "network/clientsession.h"
#include "network/transfer.h"
#include "network/transfermanager.h"
#include <samurai/io/net/socket.h>
#include <algorithm>
#include <vector>

namespace {

using Triggers = Samurai::IO::Net::SocketMonitor::Triggers;

/* The least worth waking for, so a low limit is not spent a few bytes at a time. */
constexpr size_t WORTH_WAKING = 1024;

/* Triggers a transfer in that direction is paused by taking away. */
Triggers movesBy(const QuickDC::Transfer* transfer)
{
	return transfer->isUpload() ? Triggers::Write : Triggers::Read;
}

}

QuickDC::TransferManager::TransferManager(Samurai::EventLoop& loop)
	: Samurai::MessageListener(loop)
	, loop(loop)
{
}

QuickDC::TransferManager::~TransferManager() {
	
}
		

void QuickDC::TransferManager::add(QuickDC::Transfer* transfer) {
	transfers.push_back(transfer);
	// QDBG("QuickDC::TransferManager::add(), transfers now: %i", transfers.size());
}

void QuickDC::TransferManager::remove(QuickDC::Transfer* transfer) {
	std::erase(transfers, transfer);

	/*
	 * And out of the announcements still to be made, which is the dangerous one.
	 * A transfer that has stopped waits in there for process() to tell its
	 * session, and it is only the session that then deletes it - but not every
	 * deletion comes from there. A connection dropping in the same turn as a
	 * chunk finished has the session release the transfer on the spot, and the
	 * entry left behind was dereferenced by the next process() to name a
	 * transfer that had already been freed.
	 *
	 * Every occurrence goes, so nothing can be left naming it whatever put it
	 * there.
	 */
	std::erase(pendingRemove, transfer);

	/* The connection reads its commands again once a paused download is gone; an
	   upload's own ending already stops the writes. */
	if (std::erase(paused, transfer) && transfer->isDownload())
	{
		Samurai::IO::Net::Socket* socket = transfer->getSocket();
		if (socket && socket->isMonitored()) socket->setMonitor(socket->getMonitorTrigger() | Triggers::Read);
	}
}

QuickDC::Subscription QuickDC::TransferManager::subscribe(TransferListener* listener) {
	return listeners.subscribe(listener);
}

void QuickDC::TransferManager::addListener(TransferListener* listener) {
	listeners.add(listener);
}

void QuickDC::TransferManager::removeListener(TransferListener* listener) {
	listeners.remove(listener);
}

void QuickDC::TransferManager::onTransferStarted(Transfer* xfer) {
	listeners.notify([xfer](TransferListener& l) { l.EventTransferStarted(xfer); });
}

void QuickDC::TransferManager::onTransferStopped(Transfer* xfer) {
	/*
	 * Announced here rather than from process(), because by the time the
	 * pending list is drained the owning session has already been told and the
	 * transfer is about to be deleted - the byte counts and the rate would be
	 * gone. Listeners only read the transfer, so reporting from inside
	 * Transfer::exec() is safe; deleting it is what has to wait.
	 */
	listeners.notify([xfer](TransferListener& l) {
		if (xfer->isFinished())
			l.EventTransferFinished(xfer);
		else if (xfer->getStatus() != Transfer::OK)
			l.EventTransferError(xfer);
		else
			l.EventTransferStopped(xfer);
	});

	pendingRemove.push_back(xfer);
}

size_t QuickDC::TransferManager::size() {
	return transfers.size();
}

/**
 * Remove pending transfers
 */
void QuickDC::TransferManager::process() {
	while (pendingRemove.size()) {
		Transfer* xfer = pendingRemove.back();
		pendingRemove.pop_back();
		if (!xfer) continue;

		PrivateTransferListener* session = xfer->getPrivateTransferListener();
		if (!session) continue;

		/*
		 * Named, so that a session holding more than one transfer over the life of
		 * its connection releases the one that stopped rather than whichever it
		 * happens to be holding now.
		 */
		session->onTransferStopped(xfer);
	}
}

QuickDC::Transfer* QuickDC::TransferManager::first() {
	transferIterator = transfers.begin();
	if (transferIterator != transfers.end())
		return *transferIterator;
	return 0;
}

QuickDC::Transfer* QuickDC::TransferManager::next() {
	transferIterator++;
	if (transferIterator != transfers.end())
		return *transferIterator;
	return 0;
}

size_t QuickDC::TransferManager::countUploads() {
	size_t count = 0;
	/* 'xfer' was never reassigned, so this looped forever on the first entry. */
	for (QuickDC::Transfer* xfer = first(); xfer; xfer = next()) {
		if (xfer->isUpload()) count++;
	}
	return count;

}

std::optional<size_t> QuickDC::TransferManager::freeUploadSlots(int configured) {
	if (configured <= 0) return std::nullopt;
	const size_t busy = countUploads();
	return busy >= static_cast<size_t>(configured) ? 0 : static_cast<size_t>(configured) - busy;
}

bool QuickDC::TransferManager::EventMessage(const Samurai::Message* msg)
{
	if (msg->getID() == QuickDC::MsgTransferStopped)
	{
		process();
		return true;
	}
	return false;
}





void QuickDC::TransferManager::setLimits(size_t upload, size_t download)
{
	if (budgets[0].rate == upload && budgets[1].rate == download) return;

	budgets[0] = Budget{upload};
	budgets[1] = Budget{download};
	for (Budget& budget : budgets) budget.filled = Clock::now();

	resume();
}

QuickDC::TransferManager::Budget& QuickDC::TransferManager::budgetOf(const Transfer* transfer)
{
	return budgets[transfer->isUpload() ? 0 : 1];
}

void QuickDC::TransferManager::refill(Budget& budget)
{
	/* A quarter of a second's worth can be saved up, or a second's at a low limit. */
	const double most = static_cast<double>(std::max(budget.rate / 4, std::min<size_t>(budget.rate, 4096)));

	const Clock::time_point now = Clock::now();
	const std::chrono::duration<double> since = now - budget.filled;
	budget.filled = now;
	budget.left = std::min(most, budget.left + since.count() * static_cast<double>(budget.rate));
}

size_t QuickDC::TransferManager::allow(Transfer* transfer, size_t wanted)
{
	Budget& budget = budgetOf(transfer);
	if (!budget.rate || !wanted) return wanted;

	refill(budget);

	const size_t sharing = std::max<size_t>(1, std::count_if(transfers.begin(), transfers.end(),
		[transfer](const Transfer* other) { return other->isUpload() == transfer->isUpload(); }));
	const size_t left = static_cast<size_t>(budget.left);
	const size_t share = std::max(left / sharing, std::min(left, WORTH_WAKING));
	const size_t granted = std::min(wanted, share);

	if (!granted) pause(transfer);
	return granted;
}

void QuickDC::TransferManager::spent(Transfer* transfer, size_t bytes)
{
	Budget& budget = budgetOf(transfer);
	if (budget.rate) budget.left = std::max(0.0, budget.left - static_cast<double>(bytes));
}

void QuickDC::TransferManager::pause(Transfer* transfer)
{
	Samurai::IO::Net::Socket* socket = transfer->getSocket();
	if (!socket || !socket->isMonitored()) return;

	socket->setMonitor(socket->getMonitorTrigger() & ~movesBy(transfer));
	if (std::find(paused.begin(), paused.end(), transfer) == paused.end()) paused.push_back(transfer);

	if (wake) return;

	const size_t rate = std::max<size_t>(1, budgetOf(transfer).rate);
	const auto due = std::chrono::milliseconds(std::clamp<long long>(
		static_cast<long long>(WORTH_WAKING * 1000 / rate), 10, 500));
	wake = std::make_unique<Samurai::Timer>(loop, this, due, true);
}

void QuickDC::TransferManager::resume()
{
	std::vector<Transfer*> waking;
	waking.swap(paused);

	for (Transfer* transfer : waking)
	{
		Samurai::IO::Net::Socket* socket = transfer->getSocket();
		if (socket && socket->isMonitored()) socket->setMonitor(socket->getMonitorTrigger() | movesBy(transfer));
	}
}

void QuickDC::TransferManager::EventTimeout(Samurai::Timer* timer)
{
	if (timer != wake.get()) return;

	wake.reset();
	resume();
}
