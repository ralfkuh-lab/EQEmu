#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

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
//   - spawning, anywhere, once dead_until has passed (DeathAllow::Delay; Bots:LinkedDeathCallDelaySeconds after the death);
//   - the origin logs in himself (AcquireClient clears the marker and dead_until; he stands at his bind point, see ReleaseBot).
//     op-deathlockrelog (Owner 2026-12-03): a bot death's wait ends with that login; a player death's wait (no marker) stays.
// op-playerdeath: a death of the origin as a PLAYER set dead_until alone (RecordClientDeath; never death_corpse_id, whose corpse
// the login removes), an accepted rez of that corpse takes it back (LiftClientDeath). A dead_until without a marker blocks the
// acquire like one with a marker; it goes with the first spawn after it (ConsumeDeath with corpse 0).
// op-deathlockrelog (Owner 2026-12-03): Client::Death no longer calls RecordClientDeath - a player death never locks the bot.
// The function stays for the harness; LiftClientDeath and the no-marker path only still end a wait written before that.
// Whoever clears the marker also removes the corpse (DeleteDeathCorpse + the caller's depop broadcast).
struct Death {
	uint32_t corpse_id = 0;       // 0 = the bot is not dead
	uint32_t controller_id = 0;
	uint32_t until = 0;           // unix time from which the character may be called without a resurrection (dead_until)
};

enum class DeathAllow { None, Corpse, Delay };

// nS-botorigin3b: a private connection for the few multi-statement transactions of this namespace (the shared main connection
// could interleave other statements into a transaction). Replaced, never reopened in place. UseTxConnection: tests.
Database* TxConnection();
void UseTxConnection(Database* db);
// The private connection was lost (or a statement hit a transport error): it is dropped WITHOUT any further statement on it (no
// ROLLBACK: the server rolls an open transaction back when the connection ends) and the next TxConnection() is a fresh object.
void ForgetTxConnection();
bool TxConnectionDropped();   // tests: ForgetTxConnection was called since the last UseTxConnection
// tests: run the real COMMIT but report its acknowledgement as lost / run a callback right after START TRANSACTION
extern bool g_tx_commit_ack_lost;
extern std::function<void()> g_tx_after_start;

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
// `dead_corpse` (0 = none); the corpse ROW is deleted before the UPDATE (guarded by the marker), the caller only depops the
// loaded copies.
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
// must be exactly `corpse_id` and belong to this controller; Delay: any marker, or none, whose dead_until has passed). The marker is NOT
// cleared here, see ConsumeDeath. `marker` returns the marker the row had.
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

// nU-orphanlock: a row that no live process can ever release. The World decides, because only it knows the zone processes: it
// remembers every zone's HolderId() (ServerOP_BotHolderHello) with its OS process id and calls a holder DEAD only when that zone is
// not connected AND its process is gone (same container; a zone that merely lost its world connection is alive and keeps its rows,
// a holder the World never heard of is never dead). Orphans: (a) `mode = 'bot'` or `'client'` whose holder is dead, (b) a zoning
// handoff of a bot (holder 0, handoff_ready) whose controller is not in the world any more and so can never claim it. A row held by a
// live zone is an active bot/client. The caller confirms an orphan over two sweeps; ReleaseOrphan is a conditional UPDATE bound to the
// exact mode + session + holder + handoff state it saw and leaves the death marker alone. NOT released: rows a zone holds on purpose
// while it is alive (unsaved death, open XP shares) - they end with the zone process and are then released like any other.
struct Orphan {
	uint32_t character_id = 0;
	std::string mode;
	uint32_t controller_id = 0;
	uint64_t session = 0;
	uint64_t holder = 0;
	bool handoff = false;
};
std::vector<Orphan> FindOrphans(Database& db, const std::set<uint64_t>& dead_holders, const std::function<bool(uint32_t)>& controller_online);
bool ReleaseOrphan(Database& db, const Orphan& orphan);

// The bot that holds the row has spawned after one of the ways back: the marker (corpse 0: none) and dead_until go (only this
// session/holder, only exactly this corpse). false = not confirmed, the bot must not go out.
bool ConsumeDeath(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id);
// The bot returns: ONE transaction (state row first) consumes the marker AND deletes the corpse row. Done = committed and
// acknowledged. RolledBack = nothing changed (a failure before COMMIT, or a lost connection before COMMIT). Unknown = the COMMIT
// itself got no answer: it may or may not have been applied -> ResolveConsume on ANOTHER connection decides.
enum class TxResult { Done, RolledBack, Unknown };
enum class Outcome { Committed, NotCommitted, Unclear };
TxResult ConsumeDeathWithCorpse(Database& tx, uint32_t origin_id, uint64_t session, uint32_t corpse_id);
// (both resolve with locking current reads, see the .cpp)
Outcome ResolveConsume(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id);
// the same for the death variant of AcquireClient (internal; exposed for the tests)
Outcome ResolveClientAcquire(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id);
// The client that holds the row died as a player (corpse_id: its new corpse, 0 = it left none): dead_until = that death + delay.
// No caller since op-deathlockrelog (a player death does not lock the bot); kept for the harness.
bool RecordClientDeath(Database& db, uint32_t character_id, uint64_t session, uint32_t corpse_id, uint32_t delay);
// It accepted the resurrection of corpse_id: dead_until goes, unless a later death than that corpse's set it. false = database error.
bool LiftClientDeath(Database& db, uint32_t character_id, uint64_t session, uint32_t corpse_id, uint32_t delay);
// The marker of a character (Unavailable on a database error: never "not dead").
Status ReadDeath(Database& db, uint32_t origin_id, Death& dead);

// The origin's current character_data position, read while the caller holds the client reservation (nothing else writes it
// then). Ok / Refused (no row) / Unavailable (database error); two attempts. Test hook: g_position_read_faults.
Status ReadPosition(Database& db, uint32_t character_id, Spot& spot);
extern int g_position_read_faults;   // tests: the next N reads fail
// The login destination: zone AND instance of ONE position (the confirmed one, or, after a ReturnHome / Tutorial move, the position
// that move actually wrote -- read back by the caller). Never a mix.
struct LoginTarget { uint32_t zone_id = 0; uint32_t instance_id = 0; };
LoginTarget LoginTargetFromPosition(const Spot& position);

// The tutorial move after a position transfer: zone, instance 0 and the safe coordinates in one UPDATE.
bool MoveToTutorial(Database& db, uint32_t character_id, uint32_t tutorial_zone);

// The origin's bind point (character_bind slot 0). valid = false when it has none.
Status BindSpot(Database& db, uint32_t character_id, Spot& spot);
// nU-botbind: Bind Affinity cast on a linked bot binds its ORIGIN where the bot stands. BindAllowed is Client's own rule from
// spell_effects.cpp BindAffinity (a GM / Character:BindAnywhere binds anywhere; else the zone must allow binding and it is a city,
// or the caster is the target, or the place is a special bind location) - one decision for both. WriteBindSpot writes
// character_bind (id, slot) of the origin: REPLACE, slot 0..3, a valid spot, an existing character; Ok / Refused (no such
// character, bad slot or spot) / Unavailable (database error).
bool BindAllowed(bool bind_anywhere, bool can_bind, bool is_city, bool caster_is_target, bool special_bind_location);
Status WriteBindSpot(Database& db, uint32_t character_id, int slot, const Spot& spot);
// An empty player corpse of the origin ("<Name>'s corpse", appearance from character_data) at `spot`; its id.
Status CreateDeathCorpse(Database& db, uint32_t origin_id, const Spot& spot, uint32_t& corpse_id);
bool DeleteDeathCorpse(Database& db, uint32_t corpse_id);

// What a resurrection gives, decided exactly like Client::OPRezzAnswer (the player path) from the spell and the Character:
// UseResurrectionSickness rule. -1 = left as it is. fade: buffs fade if Spells:BuffsFadeOnDeath. sickness: cast the rez sickness.
//   rez-effects spell (description 82 with the sickness rule on, or 39067): 20 % HP, no mana, fade, sickness
//   Divine Resurrection: fade, everything restored
//   any other rez spell: 5 % HP/mana/endurance in BOTH rule states (those three assignments sit outside the rule branch in the
//                         client); sickness rule on additionally: fade, and the sickness again only if the target had it
struct RezOutcome {
	int hp_pct = -1, mana_pct = -1, end_pct = -1;
	bool fade = false;
	bool sickness = false;
};
RezOutcome DecideRezEffects(bool use_sickness_rule, int effect_description, bool divine_rez, bool had_sickness);

}
