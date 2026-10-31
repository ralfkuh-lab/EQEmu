#pragma once

#include "common/bot_origin_state.h"

// nS-botorigin2: the decision logic of a zone entry whose bot_origin_state claim is not ready yet (the previous zone is
// still saving). Pure state, no I/O, so it is unit-tested without a zone (test_botorigin_cpp_harness.cpp). The client
// owns the stored packet and the timer; this class says what to do with each claim answer and whether packets may pass.
namespace BotOriginState {

class PendingClaim {
public:
	enum class Step {
		Proceed,   // claimed: go on with the entry now
		Wait,      // not ready: keep the stored entry, let the timer try again
		Resume,    // a later attempt claimed: replay the stored original entry
		Kick       // refused for good (timeout / unavailable): drop the connection
	};

	static constexpr int MaxAttempts = 20;   // one every 100 ms

	Step Begin(Status s)
	{
		if (s == Status::Ok) {
			return Step::Proceed;
		}
		if (s == Status::Refused) {
			m_pending  = true;
			m_attempts = 1;
			return Step::Wait;
		}
		Clear();
		return Step::Kick;
	}

	Step Tick(Status s)
	{
		if (!m_pending) {
			return Step::Wait;
		}
		if (s == Status::Ok) {
			Clear();
			return Step::Resume;
		}
		if (s == Status::Refused && ++m_attempts <= MaxAttempts) {
			return Step::Wait;
		}
		Clear();
		return Step::Kick;
	}

	// while pending NO packet of the connection is handled (ZoneEntry duplicates, ClientReady, updates ...)
	bool BlocksPackets() const { return m_pending; }
	bool Pending() const { return m_pending; }
	int  Attempts() const { return m_attempts; }
	void Clear() { m_pending = false; m_attempts = 0; }

private:
	bool m_pending  = false;
	int  m_attempts = 0;
};

}
