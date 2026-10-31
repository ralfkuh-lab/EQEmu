#pragma once

#include <cstdint>
#include <string>

class Database;

// nS-botorigin2: one InnoDB row per character in `bot_origin_state` decides who may be "the" instance of that
// character: the character's own client, or its linked bot (bot_origin_links) controlled by someone else. Every
// decision is ONE conditional UPDATE (row lock), the number of rows it affects is the answer. World and zone use the
// same functions. Nothing here is ever released by a timer or by a lost connection: a crash leaves the row locked
// until the documented recovery SQL runs with the whole stack down (server-patches/botorigin/botorigin_recovery.sql).
namespace BotOriginState {

enum class Status {
	Ok,
	Refused,      // the row says no (character online as client / bot already out / not the holder)
	Dead,         // nS-botorigin3: the origin is inside the lockout after the death of its linked bot (only with death_rule)
	Unavailable   // the table is missing or the database failed: the caller decides (fail open for a client, closed for a bot)
};

// Rule Bots:LinkedBotSharing, read ONCE per process at the first call (cold switch only: the stack is restarted with
// the rule and the tables in place). A runtime rule change is ignored ("stay as started"), so the gate and its
// bookkeeping can never be half applied. false: nothing in this namespace touches the database (behaviour = package 1).
bool Enabled();

// A random non-zero 64 bit value, never reused: session ids.
uint64_t NewSession();
// This process' identity (zone instance); stable for the process lifetime. Not a zone id or pid.
uint64_t HolderId();

// "idle", "client", "bot" or "" (no row / unavailable), and the controller of a bot: for messages.
std::string Mode(Database& db, uint32_t character_id);
uint32_t Controller(Database& db, uint32_t character_id);

// World character entry (all characters, only when Enabled()). idle -> client; client -> client (a relog or crash left
// the row: new session, the old session's later claim/release are no-ops); bot -> Refused. A zoning entry keeps the
// session of the running client. The session travels to the zone inside the authenticated ServerOP_ZoneIncClient.
Status AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session, bool death_rule);
// Zone connecting a client with the session world handed it: exactly one claim of THAT session, only while the
// previous zone has finished (handoff_ready = 1). Refused: wrong session / handoff not finished (the caller may retry
// briefly); never reads a session from the table.
Status ClaimClient(Database& db, uint32_t character_id, uint64_t session);
// Client left the zone. Only the holder of that session. zoning: keep the reservation and only mark the handoff;
// otherwise idle. Call only after the final save succeeded.
bool ReleaseClient(Database& db, uint32_t character_id, uint64_t session, bool zoning);

// Linked bot out for `controller_id`: idle -> bot atomically, or take over a zoning handoff of the SAME controller
// (the takeover rotates the session, so the previous holder can never release it).
Status AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session, bool death_rule);
// Bot removed (after its final save). handoff: the controller is zoning, keep the reservation and mark it claimable.
bool ReleaseBot(Database& db, uint32_t origin_id, uint64_t session, bool handoff);

// The controller's zone change was refused: every linked bot of that controller still waiting in a handoff (ready, no
// holder; its final save already succeeded) goes back to idle. Never touches a bot a zone holds.
void CancelHandoffs(Database& db, uint32_t controller_id);

// nS-botorigin3 (rule Bots:LinkedDeathRecovery): a linked bot died. death_rule on AcquireClient/AcquireBot puts "dead_until
// has passed" into the SAME conditional UPDATE that takes the row (Status::Dead when it is the lockout that said no), so a
// death booked between a separate read and the acquire can never be overtaken.
//
// Booked by the bot that holds the row (mode bot, its session, this holder) and verified (one row changed) BEFORE its
// reservation is released: the origin is locked out until dead_until (database clock, survives restarts) and the next
// instance of the character, bot or client, starts with the resurrection resources (recovery_pending).
bool BookDeath(Database& db, uint32_t origin_id, uint64_t session, uint32_t lockout_seconds);
// Seconds until the origin may be spawned/log in again (0 = free). Unavailable on a database error: never "free".
Status DeadRemaining(Database& db, uint32_t origin_id, uint32_t& remaining);
Status RecoveryPending(Database& db, uint32_t origin_id, bool& pending);
// Only after the recovered resources and buffs are saved, bound to the instance that holds the row (as_bot: mode bot,
// else mode client) with that session and this holder, and to the pending flag. false = not confirmed.
bool ClearRecovery(Database& db, uint32_t origin_id, uint64_t session, bool as_bot);

}
