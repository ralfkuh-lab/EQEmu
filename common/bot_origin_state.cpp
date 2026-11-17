#include "common/bot_origin_state.h"
#include "common/botorigin_test_hooks.h"

#include "common/database.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/races.h"
#include "common/repositories/character_corpses_repository.h"
#include "common/repositories/character_data_repository.h"
#include "common/rulesys.h"

#include <fmt/format.h>
#include <cctype>
#include <memory>
#include <random>
#include <vector>

namespace {

// One transaction on the private connection. Every statement first checks that the connection is still Connected; after a
// transport error nothing more is sent on it (a ROLLBACK would make DBcore reopen a dead connection). The server rolls back what
// a vanished connection left open.
class Txn {
public:
	explicit Txn(Database& d) : db(d) {}

	bool Exec(const std::string& q, uint32_t* affected = nullptr)
	{
		if (lost || db.GetStatus() != DBcore::Connected) {
			lost = true;
			return false;
		}

		auto r = db.QueryDatabase(q, false);   // retry off: never continued on a new connection
		if (!r.Success()) {
			LogError("bot_origin_state tx: [{}] failed (error {}: {})", q, r.ErrorNumber(), r.ErrorMessage());
			// a transport-level loss: 2006 gone away, 2013 lost during query, 2055 lost (extended), 1927 connection killed (KILL from
			// the server side, found on the test stack: DBcore keeps such a connection 'Connected'), 1053 server shutdown, 1317 interrupted
			const auto en = r.ErrorNumber();
			if (en == 2006 || en == 2013 || en == 2055 || en == 1927 || en == 1053 || en == 1317 || db.GetStatus() != DBcore::Connected) {
				lost = true;
			}

			return false;
		}

		if (affected) {
			*affected = r.RowsAffected();
		}

		return true;
	}

	bool Begin()
	{
		if (!Exec("START TRANSACTION")) {
			lost = true;   // no transaction could be opened on this connection: it is replaced for the next attempt
			return false;
		}

		began = true;
		if (BotOriginState::g_tx_after_start) {
			BotOriginState::g_tx_after_start();
		}

		return true;
	}

	// true = committed and acknowledged
	bool Commit()
	{
		BOTORIGIN_HOOK(
			// tx_commit_ack_lost: really applied, answer lost; tx_commit_rollback_lost: not applied, answer lost (the connection is
			// treated as lost in both cases and replaced, like a transport failure at the COMMIT)
			if (BotOriginHook::Take("tx_commit_ack_lost")) {
				Exec("COMMIT");
				LogInfo("BOTORIGIN_HOOK [tx_commit_ack_lost] COMMIT applied, its answer dropped");
				lost = true;
				unknown = true;
				return false;
			}
			if (BotOriginHook::Take("tx_commit_rollback_lost")) {
				Exec("ROLLBACK");
				LogInfo("BOTORIGIN_HOOK [tx_commit_rollback_lost] ROLLBACK instead of COMMIT, reported as an unanswered COMMIT");
				lost = true;
				unknown = true;
				return false;
			}
		)

		if (BotOriginState::g_tx_commit_ack_lost) {
			Exec("COMMIT");   // really applied ...
			lost = true;      // ... but the answer is reported as lost
			unknown = true;

			return false;
		}

		if (Exec("COMMIT")) {
			return true;
		}

		unknown = lost;   // a transport failure AT the commit: applied or not, nobody knows

		return false;
	}

	// safe rollback only on a connected session; a lost one is dropped
	void Abort()
	{
		if (began && !lost) {
			Exec("ROLLBACK");
		}

		if (lost) {
			BotOriginState::ForgetTxConnection();
		}
	}

	Database& db;
	bool lost = false;
	bool began = false;
	bool unknown = false;
};

// 1146 = table missing (migration not applied yet): quiet, the callers have a rule for it
bool Run(Database& db, const std::string& query, uint32_t* affected = nullptr)
{
	auto results = db.QueryDatabase(query);
	if (!results.Success()) {
		if (results.ErrorNumber() != 1146) {
			LogError("bot_origin_state: [{}] failed (error {}: {})", query, results.ErrorNumber(), results.ErrorMessage());
		}
		return false;
	}

	if (affected) {
		*affected = results.RowsAffected();
	}

	return true;
}

bool EnsureRow(Database& db, uint32_t character_id)
{
	return Run(db, fmt::format("INSERT IGNORE INTO `bot_origin_state` (`character_id`) VALUES ({})", character_id));
}

// A refused bot acquire: was it the dead marker? A failed read is Unavailable, never "not dead".
BotOriginState::Status RefusalReason(Database& db, uint32_t character_id, bool death_rule)
{
	if (!death_rule) {
		return BotOriginState::Status::Refused;
	}

	BotOriginState::Death dead;
	const auto status = BotOriginState::ReadDeath(db, character_id, dead);
	if (status != BotOriginState::Status::Ok) {
		return status;
	}

	return dead.corpse_id ? BotOriginState::Status::Dead : BotOriginState::Status::Refused;
}

}

bool BotOriginState::Enabled()
{
	static const bool enabled = RuleB(Bots, LinkedBotSharing);

	return enabled;
}

uint64_t BotOriginState::NewSession()
{
	static std::mt19937_64 rng{std::random_device{}()};
	uint64_t v = 0;
	while (!v) {
		v = rng() >> 1;                   // stays inside BIGINT for tools that read it signed
	}

	return v;
}

uint64_t BotOriginState::HolderId()
{
	static const uint64_t holder = NewSession();

	return holder;
}

std::string BotOriginState::Mode(Database& db, uint32_t character_id)
{
	auto results = db.QueryDatabase(fmt::format("SELECT `mode` FROM `bot_origin_state` WHERE `character_id` = {}", character_id));
	if (!results.Success() || !results.RowCount()) {
		return "";
	}

	return results.begin()[0];
}

uint32_t BotOriginState::Controller(Database& db, uint32_t character_id)
{
	auto results = db.QueryDatabase(fmt::format("SELECT `controller_id` FROM `bot_origin_state` WHERE `character_id` = {}", character_id));
	if (!results.Success() || !results.RowCount()) {
		return 0;
	}

	return std::stoul(results.begin()[0]);
}

BotOriginState::Status BotOriginState::AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session, bool death_rule, uint32_t& dead_corpse)
{
	session = 0;
	dead_corpse = 0;
	uint32_t affected = 0;

	if (!EnsureRow(db, character_id)) {
		return Status::Unavailable;
	}

	if (zoning) {
		auto results = db.QueryDatabase(fmt::format("SELECT `mode`, `session_id` FROM `bot_origin_state` WHERE `character_id` = {}", character_id));
		if (!results.Success() || !results.RowCount()) {
			return Status::Unavailable;
		}

		auto row = results.begin();
		const std::string mode = row[0];
		if (mode == "bot") {
			return Status::Refused;
		}

		if (mode == "client") {
			session = std::stoull(row[1]);
			return Status::Ok;
		}
	}

	// the character logs in himself while his bot is dead: the marker goes with this very UPDATE (bound to the marker that was
	// read: the corpse removal the caller does afterwards is for exactly that corpse)
	Death dead;
	if (death_rule && ReadDeath(db, character_id, dead) != Status::Ok) {
		return Status::Unavailable;
	}

	session = NewSession();

	// "bot dead": the corpse row and the marker go in ONE transaction (state row locked first); a failure before the COMMIT rolls
	// back, the dead (rezzable) state stays exactly as it was and the login is refused. A COMMIT without an answer is looked up
	// on the main connection: applied -> the login goes on, not applied -> refused, unreadable -> refused and reported.
	if (death_rule && dead.corpse_id) {
		auto* tx = TxConnection();
		if (!tx) {
			session = 0;
			return Status::Unavailable;
		}

		Txn t(*tx);
		uint32_t n = 0;
		bool ok = t.Begin();
		if (ok) {
			auto locked = tx->QueryDatabase(fmt::format("SELECT `mode`, `death_corpse_id` FROM `bot_origin_state` WHERE `character_id` = {} FOR UPDATE", character_id), false);
			if (!locked.Success()) {
				{ const auto en = locked.ErrorNumber(); t.lost = t.lost || en == 2006 || en == 2013 || en == 2055 || en == 1927 || en == 1053 || en == 1317 || tx->GetStatus() != DBcore::Connected; }
				ok = false;
			} else {
				ok = locked.RowCount() &&
					(std::string(locked.begin()[0]) == "idle" || std::string(locked.begin()[0]) == "client") &&
					std::stoul(locked.begin()[1]) == dead.corpse_id;
			}
		}

		ok = ok &&
			t.Exec(fmt::format("DELETE FROM `character_corpses` WHERE `id` = {}", dead.corpse_id)) &&
			t.Exec(fmt::format(
				"UPDATE `bot_origin_state` SET `mode` = 'client', `controller_id` = {0}, `session_id` = {1}, `holder_id` = 0, `handoff_ready` = 1, "
				"`death_corpse_id` = 0, `death_controller_id` = 0 WHERE `character_id` = {0} AND `mode` IN ('idle', 'client') AND `death_corpse_id` = {2}",
				character_id, session, dead.corpse_id), &n) && n == 1 &&
			t.Commit();

		if (ok) {
			dead_corpse = dead.corpse_id;
			return Status::Ok;
		}

		t.Abort();
		if (t.unknown) {
			const auto outcome = ResolveClientAcquire(db, character_id, session, dead.corpse_id);
			if (outcome == Outcome::Committed) {
				dead_corpse = dead.corpse_id;
				return Status::Ok;
			}

			if (outcome == Outcome::Unclear) {
				LogError("bot_origin_state: the death login commit of character [{}] got no answer and its outcome could not be read (session {}, corpse {}): state unclear, login refused", character_id, session, dead.corpse_id);
			}
		}

		session = 0;
		return Status::Unavailable;
	}

	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'client', `controller_id` = {0}, `session_id` = {1}, `holder_id` = 0, `handoff_ready` = 1{2} "
		"WHERE `character_id` = {0} AND `mode` IN ('idle', 'client'){3}",
		character_id, session,
		death_rule ? ", `death_corpse_id` = 0, `death_controller_id` = 0" : "",
		death_rule ? fmt::format(" AND `death_corpse_id` = {}", dead.corpse_id) : ""
	), &affected)) {
		session = 0;
		return Status::Unavailable;
	}

	if (affected != 1) {
		session = 0;
		return Status::Refused;
	}

	dead_corpse = dead.corpse_id;

	return Status::Ok;
}

BotOriginState::Status BotOriginState::ClaimClient(Database& db, uint32_t character_id, uint64_t session)
{
	if (!session) {
		return Status::Refused;
	}

	uint32_t affected = 0;
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `holder_id` = {}, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'client' AND `session_id` = {} AND `handoff_ready` = 1",
		HolderId(), character_id, session
	), &affected)) {
		return Status::Unavailable;
	}

	return affected == 1 ? Status::Ok : Status::Refused;
}

bool BotOriginState::ReleaseClient(Database& db, uint32_t character_id, uint64_t session, bool zoning)
{
	if (!session) {
		return false;
	}

	uint32_t affected = 0;
	const std::string set = zoning ?
		"`holder_id` = 0, `handoff_ready` = 1" :
		"`mode` = 'idle', `controller_id` = 0, `session_id` = 0, `holder_id` = 0, `handoff_ready` = 0";

	return Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET {} WHERE `character_id` = {} AND `mode` = 'client' AND `session_id` = {} AND `holder_id` = {}",
		set, character_id, session, HolderId()
	), &affected) && affected == 1;
}

BotOriginState::Status BotOriginState::AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session, bool death_rule,
	DeathAllow allow, uint32_t corpse_id, uint32_t& marker)
{
	session = 0;
	marker = 0;
	uint32_t affected = 0;

	if (!EnsureRow(db, origin_id)) {
		return Status::Unavailable;
	}

	// which marker may this spawn pass? None: only a living bot. Corpse: exactly the corpse of the rez, lent to this controller.
	// Spot: whatever marker the row has now (bind zone / Soulbinder zone). The UPDATE below is bound to that marker.
	std::string death_cond;
	if (death_rule) {
		Death dead;
		const auto read = ReadDeath(db, origin_id, dead);
		if (read != Status::Ok) {
			return read;
		}

		if (dead.corpse_id) {
			const bool passes = (allow == DeathAllow::Spot) ||
				(allow == DeathAllow::Corpse && dead.corpse_id == corpse_id && dead.controller_id == controller_id);
			if (!passes) {
				return Status::Dead;
			}
		}

		marker = dead.corpse_id;
		death_cond = fmt::format(" AND `death_corpse_id` = {}", dead.corpse_id);
	}

	const uint64_t fresh = NewSession();
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'bot', `controller_id` = {}, `session_id` = {}, `holder_id` = {}, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'idle'{}",
		controller_id, fresh, HolderId(), origin_id, death_cond
	), &affected)) {
		marker = 0;
		return Status::Unavailable;
	}

	if (affected == 1) {
		session = fresh;
		return Status::Ok;
	}

	marker = 0;

	// not idle: the only other way in is a zoning handoff of the same controller; the takeover gets a fresh session
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `holder_id` = {}, `session_id` = {}, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'bot' AND `controller_id` = {} AND `handoff_ready` = 1",
		HolderId(), fresh, origin_id, controller_id
	), &affected)) {
		return Status::Unavailable;
	}

	if (affected != 1) {
		return RefusalReason(db, origin_id, death_rule);
	}

	session = fresh;

	return Status::Ok;
}

bool BotOriginState::ReleaseBot(Database& db, uint32_t origin_id, uint64_t session, bool handoff, const Spot* spot, const Death* dead)
{
	if (!session) {
		return false;
	}

	uint32_t affected = 0;
	std::string set = handoff ?
		"s.`holder_id` = 0, s.`handoff_ready` = 1" :
		"s.`mode` = 'idle', s.`controller_id` = 0, s.`session_id` = 0, s.`holder_id` = 0, s.`handoff_ready` = 0";

	if (dead && dead->corpse_id) {
		set += fmt::format(", s.`death_corpse_id` = {}, s.`death_controller_id` = {}", dead->corpse_id, dead->controller_id);
	}

	std::string from = "`bot_origin_state` s";
	if (spot && spot->valid) {
		// one multi-table UPDATE: the release and the origin's new position happen together or not at all
		from += " JOIN `character_data` c ON c.`id` = s.`character_id`";
		set += fmt::format(
			", c.`zone_id` = {}, c.`zone_instance` = {}, c.`x` = {}, c.`y` = {}, c.`z` = {}, c.`heading` = {}",
			spot->zone_id, spot->instance_id, spot->x, spot->y, spot->z, spot->heading
		);
	}

	// rows found/changed: 1 for the state row alone, up to 2 with the join (CLIENT_FOUND_ROWS); no match = 0
	return Run(db, fmt::format(
		"UPDATE {} SET {} WHERE s.`character_id` = {} AND s.`mode` = 'bot' AND s.`session_id` = {} AND s.`holder_id` = {}",
		from, set, origin_id, session, HolderId()
	), &affected) && affected >= 1;
}

void BotOriginState::CancelHandoffs(Database& db, uint32_t controller_id)
{
	Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'idle', `controller_id` = 0, `session_id` = 0, `holder_id` = 0, `handoff_ready` = 0 "
		"WHERE `mode` = 'bot' AND `controller_id` = {} AND `handoff_ready` = 1 AND `holder_id` = 0",
		controller_id
	));
}

std::vector<BotOriginState::Orphan> BotOriginState::FindOrphans(
	Database& db, const std::set<uint64_t>& dead_holders, const std::function<bool(uint32_t)>& controller_online)
{
	std::vector<Orphan> out;
	auto results = db.QueryDatabase(
		"SELECT `character_id`, `mode`, `controller_id`, `session_id`, `holder_id`, `handoff_ready` FROM `bot_origin_state` WHERE `mode` <> 'idle'"
	);
	if (!results.Success()) {
		return out;
	}

	for (auto row = results.begin(); row != results.end(); ++row) {
		Orphan o;
		o.character_id = std::stoul(row[0]);
		o.mode = row[1];
		o.controller_id = std::stoul(row[2]);
		o.session = std::stoull(row[3]);
		o.holder = std::stoull(row[4]);
		o.handoff = std::stoi(row[5]) != 0;

		const bool dead_holder = o.holder != 0 && dead_holders.count(o.holder);
		const bool lost_handoff = o.mode == "bot" && o.holder == 0 && o.handoff && !controller_online(o.controller_id);
		if (dead_holder || lost_handoff) {
			out.push_back(o);
		}
	}

	return out;
}

bool BotOriginState::ReleaseOrphan(Database& db, const Orphan& orphan)
{
	if (orphan.mode != "bot" && orphan.mode != "client") {
		return false;
	}

	uint32_t affected = 0;

	return Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'idle', `controller_id` = 0, `session_id` = 0, `holder_id` = 0, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = '{}' AND `session_id` = {} AND `holder_id` = {} AND `handoff_ready` = {}",
		orphan.character_id, orphan.mode, orphan.session, orphan.holder, orphan.handoff ? 1 : 0
	), &affected) && affected == 1;
}

bool BotOriginState::ConsumeDeath(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id)
{
	if (!session || !corpse_id) {
		return false;
	}

	uint32_t affected = 0;

	return Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `death_corpse_id` = 0, `death_controller_id` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'bot' AND `session_id` = {} AND `holder_id` = {} AND `death_corpse_id` = {}",
		origin_id, session, HolderId(), corpse_id
	), &affected) && affected == 1;
}

BotOriginState::Status BotOriginState::ReadDeath(Database& db, uint32_t origin_id, Death& dead)
{
	dead = Death{};
	auto results = db.QueryDatabase(fmt::format(
		"SELECT `death_corpse_id`, `death_controller_id` FROM `bot_origin_state` WHERE `character_id` = {}", origin_id
	));
	if (!results.Success()) {
		return Status::Unavailable;
	}

	if (results.RowCount()) {
		auto row = results.begin();
		dead.corpse_id = std::stoul(row[0]);
		dead.controller_id = std::stoul(row[1]);
	}

	return Status::Ok;
}

BotOriginState::Status BotOriginState::BindSpot(Database& db, uint32_t character_id, Spot& spot)
{
	spot = Spot{};
	auto results = db.QueryDatabase(fmt::format(
		"SELECT `zone_id`, `instance_id`, `x`, `y`, `z`, `heading` FROM `character_bind` WHERE `id` = {} AND `slot` = 0", character_id
	));
	if (!results.Success()) {
		return Status::Unavailable;
	}

	if (results.RowCount()) {
		auto row = results.begin();
		spot.valid = true;
		spot.zone_id = std::stoul(row[0]);
		spot.instance_id = std::stoul(row[1]);
		spot.x = std::stof(row[2]);
		spot.y = std::stof(row[3]);
		spot.z = std::stof(row[4]);
		spot.heading = std::stof(row[5]);
	}

	return Status::Ok;
}

bool BotOriginState::BindAllowed(bool bind_anywhere, bool can_bind, bool is_city, bool caster_is_target, bool special_bind_location)
{
	return bind_anywhere || (can_bind && (is_city || caster_is_target || special_bind_location));
}

BotOriginState::Status BotOriginState::WriteBindSpot(Database& db, uint32_t character_id, int slot, const Spot& spot)
{
	if (slot < 0 || slot > 3 || !spot.valid || !spot.zone_id) {
		return Status::Refused;
	}

	auto exists = db.QueryDatabase(fmt::format("SELECT 1 FROM `character_data` WHERE `id` = {}", character_id));
	if (!exists.Success()) {
		return Status::Unavailable;
	}

	if (!exists.RowCount()) {
		return Status::Refused;
	}

	auto results = db.QueryDatabase(fmt::format(
		"REPLACE INTO `character_bind` (`id`, `slot`, `zone_id`, `instance_id`, `x`, `y`, `z`, `heading`) VALUES ({}, {}, {}, {}, {}, {}, {}, {})",
		character_id, slot, spot.zone_id, spot.instance_id, spot.x, spot.y, spot.z, spot.heading
	));

	return results.Success() ? Status::Ok : Status::Unavailable;
}

BotOriginState::Status BotOriginState::CreateDeathCorpse(Database& db, uint32_t origin_id, const Spot& spot, uint32_t& corpse_id)
{
	corpse_id = 0;
	const auto c = CharacterDataRepository::FindOne(db, origin_id);
	if (!c.id) {
		return Status::Refused;
	}

	auto e = CharacterCorpsesRepository::NewEntity();
	e.charid        = origin_id;
	e.charname      = c.name;
	e.zone_id       = spot.zone_id;
	e.instance_id   = spot.instance_id;
	e.x             = spot.x;
	e.y             = spot.y;
	e.z             = spot.z;
	e.heading       = spot.heading;
	e.time_of_death = std::time(nullptr);
	e.size          = static_cast<uint32_t>(GetRaceGenderDefaultHeight(c.race, c.gender));
	e.level         = c.level;
	e.race          = c.race;
	e.gender        = c.gender;
	e.class_        = c.class_;
	e.deity         = c.deity;
	e.texture       = 0xFF;
	e.helm_texture  = 0xFF;
	e.hair_color    = c.hair_color;
	e.beard_color   = c.beard_color;
	e.eye_color_1   = c.eye_color_1;
	e.eye_color_2   = c.eye_color_2;
	e.hair_style    = c.hair_style;
	e.face          = c.face;
	e.beard         = c.beard;
	e.drakkin_heritage = c.drakkin_heritage;
	e.drakkin_tattoo   = c.drakkin_tattoo;
	e.drakkin_details  = c.drakkin_details;
	e.killed_by     = 0;
	e.rezzable      = 1;
	e.rez_time      = RuleI(Character, CorpseResTime);   // the standard window; it only runs while the origin is online, which he is not while his bot is out

	e = CharacterCorpsesRepository::InsertOne(db, e);
	corpse_id = e.id;

	return corpse_id ? Status::Ok : Status::Unavailable;
}

bool BotOriginState::DeleteDeathCorpse(Database& db, uint32_t corpse_id)
{
	return corpse_id && Run(db, fmt::format("DELETE FROM `character_corpses` WHERE `id` = {}", corpse_id));
}

const std::set<std::string>& BotOriginState::SoulbinderZones(Database& db)
{
	static std::set<std::string> zones;
	static bool loaded = false;

	if (!loaded) {
		auto results = db.QueryDatabase(
			"SELECT DISTINCT LOWER(s2.`zone`) FROM `spawn2` s2 "
			"JOIN `spawnentry` se ON se.`spawngroupID` = s2.`spawngroupID` "
			"JOIN `npc_types` n ON n.`id` = se.`npcID` WHERE n.`name` LIKE 'Soulbinder%'"
		);
		if (results.Success()) {
			for (auto row : results) {
				zones.insert(row[0]);
			}

			loaded = !zones.empty();   // an empty result is a failure too: retried at the next spawn, never cached as "no cities"
		}
	}

	return zones;
}

bool BotOriginState::SpawnSpotAllowed(Database& db, uint32_t origin_id, uint32_t zone_id, const std::string& zone_short_name)
{
	Spot bind;
	if (BindSpot(db, origin_id, bind) == Status::Ok && bind.valid && bind.zone_id == zone_id) {
		return true;
	}

	std::string lower = zone_short_name;
	for (auto& c : lower) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}

	return SoulbinderZones(db).count(lower) > 0 || TeleportZones(db).count(lower) > 0;
}

BotOriginState::RezOutcome BotOriginState::DecideRezEffects(bool use_sickness_rule, int effect_description, bool divine_rez, bool had_sickness)
{
	RezOutcome o;

	// the condition as written in Client::OPRezzAnswer: (rule && 82) || 39067
	if ((use_sickness_rule && effect_description == 82) || effect_description == 39067) {
		o.hp_pct = 20;
		o.mana_pct = 0;
		o.fade = true;
		o.sickness = true;
	} else if (divine_rez) {
		o.hp_pct = o.mana_pct = o.end_pct = 100;
		o.fade = true;
	} else {
		// any other rez: the three 5 percent assignments are outside the sickness-rule branch in the client
		o.hp_pct = o.mana_pct = o.end_pct = 5;
		if (use_sickness_rule) {
			o.fade = true;
			o.sickness = had_sickness;
		}
	}

	return o;
}

const std::set<std::string>& BotOriginState::TeleportZones(Database& db)
{
	static std::set<std::string> zones;
	static bool loaded = false;

	if (!loaded) {
		std::string effects;
		for (int slot = 1; slot <= 12; slot++) {
			effects += fmt::format("{}s.`effectid{}` IN (83, 104)", slot > 1 ? " OR " : "", slot);
		}

		// Druid = classes6, Wizard = classes13; 255 = cannot use it
		auto results = db.QueryDatabase(fmt::format(
			"SELECT DISTINCT LOWER(s.`teleport_zone`) FROM `spells_new` s JOIN `zone` z ON LOWER(z.`short_name`) = LOWER(s.`teleport_zone`) "
			"WHERE s.`teleport_zone` NOT IN ('', 'same', 'bind') AND (s.`classes6` BETWEEN 1 AND 254 OR s.`classes13` BETWEEN 1 AND 254) AND ({})",
			effects
		));
		if (results.Success()) {
			for (auto row : results) {
				zones.insert(row[0]);
			}

			loaded = !zones.empty();
		}
	}

	return zones;
}

namespace {
Database* g_forced_tx = nullptr;
bool g_tx_dropped = false;

}

bool BotOriginState::g_tx_commit_ack_lost = false;
std::function<void()> BotOriginState::g_tx_after_start;

void BotOriginState::UseTxConnection(Database* db)
{
	g_forced_tx = db;
	g_tx_dropped = false;
}

void BotOriginState::ForgetTxConnection()
{
	g_tx_dropped = true;
}

bool BotOriginState::TxConnectionDropped()
{
	return g_tx_dropped;
}

Database* BotOriginState::TxConnection()
{
	if (g_forced_tx) {
		return g_forced_tx;
	}

	static std::unique_ptr<Database> db;
	if (g_tx_dropped) {
		db.reset();   // the lost object is destroyed only now, between two attempts
		g_tx_dropped = false;
	}

	if (db && db->GetStatus() == DBcore::Connected) {
		return db.get();
	}

	db = std::make_unique<Database>();
	const auto* c = EQEmuConfig::get();
	if (!c || !db->Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort, "bot origin state tx")) {
		db.reset();
		return nullptr;
	}

	return db.get();
}

BotOriginState::TxResult BotOriginState::ConsumeDeathWithCorpse(Database& tx, uint32_t origin_id, uint64_t session, uint32_t corpse_id)
{
	if (!session || !corpse_id) {
		return TxResult::RolledBack;
	}

	Txn t(tx);
	uint32_t affected = 0;
	if (t.Begin() &&
		// state row first (the UPDATE takes its lock), then the corpse
		t.Exec(fmt::format(
			"UPDATE `bot_origin_state` SET `death_corpse_id` = 0, `death_controller_id` = 0 "
			"WHERE `character_id` = {} AND `mode` = 'bot' AND `session_id` = {} AND `holder_id` = {} AND `death_corpse_id` = {}",
			origin_id, session, HolderId(), corpse_id), &affected) && affected == 1 &&
		t.Exec(fmt::format("DELETE FROM `character_corpses` WHERE `id` = {}", corpse_id)) &&
		t.Commit()) {
		return TxResult::Done;
	}

	t.Abort();

	return t.unknown ? TxResult::Unknown : TxResult::RolledBack;
}

// The decision about an unanswered COMMIT is taken with LOCKING current reads on an independent connection: the old transaction still
// holds the state row's lock until it has really committed or rolled back, so the read waits for it. A plain consistent read could see
// the old snapshot (old marker, corpse still there) while the commit is in flight and call that "not committed". A lock wait that times
// out or any other error is Unclear, never NotCommitted.
namespace {
bool LockedState(Database& db, uint32_t origin_id, std::vector<std::string>& row)
{
	auto r = db.QueryDatabase(std::string(fmt::format(
		"SELECT `mode`, `session_id`, `death_corpse_id` FROM `bot_origin_state` WHERE `character_id` = {} FOR UPDATE", origin_id)), false);
	if (!r.Success() || !r.RowCount()) {
		return false;
	}

	auto first = r.begin();
	row = {first[0], first[1], first[2]};

	return true;
}

bool LockedCorpse(Database& db, uint32_t corpse_id, bool& exists)
{
	auto r = db.QueryDatabase(std::string(fmt::format("SELECT `id` FROM `character_corpses` WHERE `id` = {} FOR UPDATE", corpse_id)), false);
	if (!r.Success()) {
		return false;
	}

	exists = r.RowCount() != 0;

	return true;
}
}

BotOriginState::Outcome BotOriginState::ResolveConsume(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id)
{
	std::vector<std::string> row;
	bool corpse_exists = false;
	if (!LockedState(db, origin_id, row) || !LockedCorpse(db, corpse_id, corpse_exists)) {
		return Outcome::Unclear;
	}

	if (row[0] != "bot" || std::stoull(row[1]) != session) {
		return Outcome::Unclear;
	}

	const auto marker = std::stoul(row[2]);
	if (marker == 0 && !corpse_exists) {
		return Outcome::Committed;
	}

	if (marker == corpse_id && corpse_exists) {
		return Outcome::NotCommitted;
	}

	return Outcome::Unclear;
}

BotOriginState::Outcome BotOriginState::ResolveClientAcquire(Database& db, uint32_t origin_id, uint64_t session, uint32_t corpse_id)
{
	std::vector<std::string> row;
	bool corpse_exists = false;
	if (!LockedState(db, origin_id, row) || !LockedCorpse(db, corpse_id, corpse_exists)) {
		return Outcome::Unclear;
	}

	if (row[0] == "client" && std::stoull(row[1]) == session && std::stoul(row[2]) == 0 && !corpse_exists) {
		return Outcome::Committed;
	}

	if (row[0] == "idle" && std::stoul(row[2]) == corpse_id && corpse_exists) {
		return Outcome::NotCommitted;
	}

	return Outcome::Unclear;
}

// The login-while-dead move to the tutorial zone: the COMPLETE destination is persisted, instance 0 included (MoveCharacterToZone, the
// general helper, leaves zone_instance alone and is not changed for its other callers).
bool BotOriginState::MoveToTutorial(Database& db, uint32_t character_id, uint32_t tutorial_zone)
{
	return Run(db, fmt::format(
		"UPDATE `character_data` SET `zone_id` = {}, `zone_instance` = 0, `x` = -1, `y` = -1, `z` = -1 WHERE `id` = {}", tutorial_zone, character_id
	));
}

int BotOriginState::g_position_read_faults = 0;

BotOriginState::Status BotOriginState::ReadPosition(Database& db, uint32_t character_id, Spot& spot)
{
	spot = Spot{};
	for (int attempt = 0; attempt < 2; attempt++) {
		if (g_position_read_faults > 0) {
			g_position_read_faults--;
			continue;
		}

		auto results = db.QueryDatabase(fmt::format(
			"SELECT `zone_id`, `zone_instance`, `x`, `y`, `z`, `heading` FROM `character_data` WHERE `id` = {}", character_id
		));
		if (!results.Success()) {
			continue;
		}

		if (!results.RowCount()) {
			return Status::Refused;
		}

		auto row = results.begin();
		spot.valid = true;
		spot.zone_id = std::stoul(row[0]);
		spot.instance_id = std::stoul(row[1]);
		spot.x = std::stof(row[2]);
		spot.y = std::stof(row[3]);
		spot.z = std::stof(row[4]);
		spot.heading = std::stof(row[5]);

		return Status::Ok;
	}

	return Status::Unavailable;
}

BotOriginState::LoginTarget BotOriginState::LoginTargetFromPosition(const Spot& position)
{
	return LoginTarget{position.zone_id, position.instance_id};
}
