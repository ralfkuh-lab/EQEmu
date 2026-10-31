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
	Unavailable   // the table is missing or the database failed: the caller decides (fail open for a client, closed for a bot)
};

// A random non-zero 64 bit value, never reused: session ids.
uint64_t NewSession();
// This process' identity (zone instance); stable for the process lifetime. Not a zone id or pid.
uint64_t HolderId();

// "idle", "client", "bot" or "" (no row / unavailable), and the controller of a bot: for messages.
std::string Mode(Database& db, uint32_t character_id);
uint32_t Controller(Database& db, uint32_t character_id);

// World character entry (all characters). idle -> client; client -> client (a relog or crash left the row: new session,
// the old session's later release is a no-op); bot -> Refused. A zoning entry keeps the session of the running client.
Status AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session);
// Zone connecting a client: record this process as holder, read the session. false: no client row (stay untracked).
bool ClaimClient(Database& db, uint32_t character_id, uint64_t& session);
// Client left the zone. zoning: keep the reservation and only mark the handoff; otherwise (after the final save) idle.
bool ReleaseClient(Database& db, uint32_t character_id, uint64_t session, bool zoning);

// Linked bot out for `controller_id`: idle -> bot atomically, or take over a zoning handoff of the SAME controller.
Status AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session);
// Bot removed (after its final save). handoff: the controller is zoning, keep the reservation and mark it claimable.
bool ReleaseBot(Database& db, uint32_t origin_id, uint64_t session, bool handoff);

}
