#pragma once

#include <cstdint>
#include <set>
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
	Dead,         // nS-botorigin3b: the linked bot is dead (bot_origin_state.death_corpse_id) and this spawn is not one of the ways back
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

// nS-botorigin3b (rule Bots:LinkedDeathRecovery, needs sharing): the death model of a linked bot. A dead bot leaves an empty
// player corpse of its origin (character_corpses) and the row stays mode idle with death_corpse_id = that corpse and
// death_controller_id = the controller that lost it ("bot dead"). Ways back, each decided inside the conditional UPDATE of the
// acquire (a marker that changed in between can never be overtaken):
//   - a normal resurrection of that corpse (DeathAllow::Corpse), only for the controller it was lent to;
//   - spawning in the origin's bind zone or in a zone with a Soulbinder (DeathAllow::Spot);
//   - the origin logs in himself (AcquireClient clears the marker; he stands at his bind point, see ReleaseBot).
// Whoever clears the marker also removes the corpse (DeleteDeathCorpse + the caller's depop broadcast).
struct Death {
	uint32_t corpse_id = 0;       // 0 = the bot is not dead
	uint32_t controller_id = 0;
};

enum class DeathAllow { None, Corpse, Spot };

// A place in the world for character_data (zone_id, zone_instance, x, y, z, heading).
struct Spot {
	bool valid = false;
	uint32_t zone_id = 0;
	uint32_t instance_id = 0;
	float x = 0.0f, y = 0.0f, z = 0.0f, heading = 0.0f;
};

// World character entry (all characters, only when Enabled()). idle -> client; client -> client (a relog or crash left
// the row: new session, the old session's later claim/release are no-ops); bot -> Refused. A zoning entry keeps the
// session of the running client. The session travels to the zone inside the authenticated ServerOP_ZoneIncClient.
// death_rule (Bots:LinkedDeathRecovery): a "bot dead" marker is cleared in the same UPDATE and its corpse id returned in
// `dead_corpse` (0 = none); the caller removes that corpse.
Status AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session, bool death_rule, uint32_t& dead_corpse);
// Zone connecting a client with the session world handed it: exactly one claim of THAT session, only while the
// previous zone has finished (handoff_ready = 1). Refused: wrong session / handoff not finished (the caller may retry
// briefly); never reads a session from the table.
Status ClaimClient(Database& db, uint32_t character_id, uint64_t session);
// Client left the zone. Only the holder of that session. zoning: keep the reservation and only mark the handoff;
// otherwise idle. Call only after the final save succeeded.
bool ReleaseClient(Database& db, uint32_t character_id, uint64_t session, bool zoning);

// Linked bot out for `controller_id`: idle -> bot atomically, or take over a zoning handoff of the SAME controller
// (the takeover rotates the session, so the previous holder can never release it).
// death_rule: a dead marker blocks the acquire (Status::Dead) unless `allow` says this spawn is a way back (Corpse: the marker
// must be exactly `corpse_id` and belong to this controller; Spot: any marker). The marker is NOT cleared here, see
// ConsumeDeath. `marker` returns the marker the row had.
Status AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session, bool death_rule,
	DeathAllow allow, uint32_t corpse_id, uint32_t& marker);
// Bot removed (after its final save). handoff: the controller is zoning, keep the reservation and mark it claimable.
// spot (valid): in the SAME statement the origin's character_data position (zone_id, zone_instance, x, y, z, heading) is set
// to it, so the release and the position transfer are one atomic step (a missing character_data row fails the release and
// leaves the row locked). dead (corpse_id != 0): the row additionally becomes "bot dead".
bool ReleaseBot(Database& db, uint32_t origin_id, uint64_t session, bool handoff, const Spot* spot = nullptr, const Death* dead = nullptr);

// the P2 call shapes (death rule off)
inline Status AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session)
{
	uint32_t dead_corpse = 0;
	return AcquireClient(db, character_id, zoning, session, false, dead_corpse);
}
inline Status AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session)
{
	uint32_t marker = 0;
	return AcquireBot(db, origin_id, controller_id, session, false, DeathAllow::None, 0, marker);
}

// The controller's zone change was refused: every linked bot of that controller still waiting in a handoff (ready, no
// holder; its final save already succeeded) goes back to idle. Never touches a bot a zone holds.
void CancelHandoffs(Database& db, uint32_t controller_id);

// The bot that holds the row has spawned after one of the ways back: the marker goes (only this session/holder, only exactly
// this corpse). false = not confirmed, the bot must not go out.
bool ConsumeDeath(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id);
// The marker of a character (Unavailable on a database error: never "not dead").
Status ReadDeath(Database& db, uint32_t origin_id, Death& dead);

// The origin's bind point (character_bind slot 0). valid = false when it has none.
Status BindSpot(Database& db, uint32_t character_id, Spot& spot);
// An empty player corpse of the origin ("<Name>'s corpse", appearance from character_data) at `spot`; its id.
Status CreateDeathCorpse(Database& db, uint32_t origin_id, const Spot& spot, uint32_t& corpse_id);
bool DeleteDeathCorpse(Database& db, uint32_t corpse_id);
// May a bot of this origin be spawned (again) in this zone after its death? Where a respawned player stands: the origin's bind
// zone (character_bind slot 0, the zone id; the instance is not compared) or a zone with a Soulbinder. A failed read is false.
bool SpawnSpotAllowed(Database& db, uint32_t origin_id, uint32_t zone_id, const std::string& zone_short_name);
// Short names (lower case) of the zones with an NPC named Soulbinder* in the spawn data, read once per process.
const std::set<std::string>& SoulbinderZones(Database& db);

}
