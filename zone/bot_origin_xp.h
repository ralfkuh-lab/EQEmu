#pragma once

#include "zone/experience.h"

#include <cstdint>
#include <functional>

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
	Unclear    // COMMIT was sent but not confirmed: ask again with the SAME sequence (Replay or Ok), never skip ahead
};

struct Outcome {
	Status                  status = Status::Failed;
	Experience::KillAward   award;      // Ok only
	bool                    began = false;   // the transaction was started (false: Failed before anything was sent)
};

// Called inside the transaction with the freshly locked character_data values; returns the award (it builds the kill zone
// context for the stored level and runs Experience::AwardKill).
using ComputeFn = std::function<Experience::KillAward(const Experience::StoredProgression &)>;

// The sequence the next award of this session has to carry is `last_xp_seq + 1`; false: row/column missing or no session.
bool ReadSequence(Database &db, uint32_t origin_id, uint64_t session, uint64_t &last_seq);

// `db` must be a connection nobody else uses between the statements (the zone's private XP connection).
Outcome Award(Database &db, uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute);

// The zone's XP award on its private connection (Award + one fresh connection when the idle one had died before BEGIN).
Outcome AwardPrivate(uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute);

// The zone's private XP connection (same credentials as the main one), opened on first use; nullptr when it fails.
Database *Connection();

}
