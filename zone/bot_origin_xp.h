#pragma once

#include "zone/experience.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>

class Database;

// zone/exp.cpp: the XP context of the zone a kill happens in, for a recipient of this level (Client::GetExpZoneContext and
// the linked bot award use this one function; the character modifiers are only read with Character:EnableCharacterEXPMods)
Experience::ZoneContext KillZoneContext(uint8_t level, float character_exp_mod, float character_aa_exp_mod);

// nS-botorigin5: the XP of a linked bot goes to its origin character, whose client is NOT in the world (mode 'bot' in
// bot_origin_state). One kill, one origin = one transaction on a PRIVATE connection with DBcore's retry switched off for
// every statement: a retried statement after a lost connection would run outside the transaction, in autocommit.
// Lock order: bot_origin_state row -> character_data row (both FOR UPDATE). The decision "may this bot award?" is made on
// the locked state row (mode, session, holder, no handoff) and the sequence number; the numbers come from the shared
// experience core (Experience::AwardKill), the write is a targeted UPDATE of the XP columns only (never a whole profile).
namespace BotOriginXP {

enum class Status {
	Ok,        // committed, `award` holds the new values
	Replay,    // this sequence was already committed (an earlier, unclear attempt): nothing was done again
	Refused,   // the state row says this bot is not the holder / the sequence does not follow: permanent for this bot
	Failed,    // not applied for sure (error before COMMIT; the transaction is rolled back / dead with the connection)
	Unclear,   // COMMIT was sent but not confirmed: ask again with the SAME sequence (Replay or Ok), never skip ahead
	Skipped    // the adapter refused this kill (a documented limit): rolled back, no sequence consumed
};

struct Outcome {
	Status                  status = Status::Failed;
	Experience::KillAward   award;      // Ok: the new values; Replay: the stored values (changed == false)
	bool                    began = false;   // the transaction was started (false: Failed before anything was sent)
};

// Called inside the transaction with the freshly locked character_data values; returns the award (it builds the kill zone
// context for the stored level and runs Experience::AwardKill).
struct ComputeResult {
	enum class Kind { Award, Skip, Error } kind = Kind::Error;
	Experience::KillAward award;
};

// `tx_db` is the transaction's connection: further reads the award needs (character modifiers) go through it, with retry
// off, and a failed read is Kind::Error (nothing is committed, never a default value).
using ComputeFn = std::function<ComputeResult(const Experience::StoredProgression &, Database &tx_db)>;

// character_exp_modifiers of the origin for the kill zone, on the transaction's connection. false: the read failed.
bool ReadCharacterModifiers(Database &tx_db, uint32_t origin_id, uint32_t zone_id, int16_t instance_version, float &exp_mod, float &aa_mod);

// The sequence the next award of this session has to carry is `last_xp_seq + 1`; false: row/column missing or no session.
bool ReadSequence(Database &db, uint32_t origin_id, uint64_t session, uint64_t &last_seq);

// `db` must be a connection nobody else uses between the statements (the zone's private XP connection).
Outcome Award(Database &db, uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute);

// The bookkeeping of one bot object between kills and the database (queue, sequence, rebuild). It knows nothing about Bot:
// everything it needs comes in through Hooks, so the same code runs in the zone and in the scratch-DB test.
class Ledger {
public:
	struct Kill { uint64_t pool; uint8_t highest_level; uint8_t con; };

	struct Hooks {
		std::function<bool(uint64_t &last_seq)> read_sequence;                   // BotOriginXP::ReadSequence
		std::function<Outcome(uint64_t seq, const Kill &)> award;                // AwardPrivate with the compute callback
		std::function<bool(uint8_t level)> rebuild;                              // false: not fully rebuilt, retried
		std::function<void(const std::string &)> tell;                           // visible to the controller and the log
		std::function<void(const Kill &, const Outcome &, uint64_t seq)> booked; // log line for a committed share
	};

	static constexpr size_t kMaxQueued = 500;

	// Every share is kept until it is booked. false: the queue is full and the share was NOT kept (told once).
	bool Queue(const Kill &kill, const Hooks &h);
	// Books the queued shares in order, the first failure stops it. true: nothing left to book and rebuilt.
	bool Process(const Hooks &h);
	// Before the character is handed back (camp/zoning/death): tries hard; false = shares are left, do not release.
	bool Flush(const Hooks &h);

	size_t Pending() const { return m_queue.size(); }
	bool   IsOff() const { return m_off; }
	bool   NeedsWork() const { return !m_queue.empty() || m_rebuild_level; }
	uint64_t Sequence() const { return m_seq; }

private:
	bool Book(const Kill &kill, const Hooks &h);
	void Committed(uint8_t level, const Hooks &h);

	std::deque<Kill> m_queue;
	uint64_t m_seq = 0;
	bool m_seq_known = false;
	bool m_off = false;           // the state row refused us: permanent for this object
	bool m_told = false;
	bool m_overflow = false;
	uint8_t m_rebuild_level = 0;  // committed origin level the bot is not fully rebuilt to yet
};

// The zone's XP award on its private connection (Award + one fresh connection when the idle one had died before BEGIN).
Outcome AwardPrivate(uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute);

// The zone's private XP connection (same credentials as the main one), opened on first use; nullptr when it fails.
Database *Connection();

}
