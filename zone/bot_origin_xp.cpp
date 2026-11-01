#include "zone/bot_origin_xp.h"

#include "common/bot_origin_state.h"
#include "common/botorigin_test_hooks.h"
#include "common/database.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/strings.h"

#include <fmt/format.h>
#include <map>
#include <memory>

namespace {

const char *kProfileColumns =
	"`level`, `level2`, `race`, `class`, `exp`, `exp_enabled`, `aa_exp`, `aa_points`, `aa_points_spent`, `e_percent_to_aa`, `points`, `leadership_exp_on`";

template <class Row>
Experience::StoredProgression ParseProfile(Row row)
{
	Experience::StoredProgression s{};
	s.level             = Strings::ToUnsignedInt(row[0]);
	s.level2            = Strings::ToUnsignedInt(row[1]);
	s.base_race         = Strings::ToUnsignedInt(row[2]);
	s.class_id          = Strings::ToUnsignedInt(row[3]);
	s.exp               = Strings::ToUnsignedInt(row[4]);
	s.exp_enabled       = Strings::ToInt(row[5]) != 0;
	s.aa_exp            = Strings::ToUnsignedInt(row[6]);
	s.aa_points         = Strings::ToUnsignedInt(row[7]);
	s.aa_points_spent   = Strings::ToUnsignedInt(row[8]);
	s.per_aa            = Strings::ToUnsignedInt(row[9]);
	s.points            = Strings::ToUnsignedInt(row[10]);
	s.leadership_active = Strings::ToInt(row[11]) != 0;
	return s;
}

// Every statement of the transaction: connection must still be the one BEGIN ran on, retry off.
struct Tx {
	Database &db;
	bool      begun = false;
	bool      lost  = false;

	explicit Tx(Database &d) : db(d) {}

	// Never lets DBcore reconnect: its reopen after an error (Open: mysql_close + mysql_init on the same pointer) is a
	// use-after-free, and a reconnect inside a transaction would silently start a new session. A dead connection is
	// replaced by a fresh Database object (BotOriginXP::AwardPrivate).
	bool Begin()
	{
		if (db.GetStatus() != DBcore::Connected) {
			return false;
		}

		auto ping = db.QueryDatabase(std::string("SELECT 1"), false);
		if (!ping.Success() || db.GetStatus() != DBcore::Connected) {
			return false;
		}

		auto r = db.QueryDatabase(std::string("START TRANSACTION"), false);
		begun  = r.Success();

		return begun;
	}

	bool Exec(const std::string &query, MySQLRequestResult &out)
	{
		if (db.GetStatus() != DBcore::Connected) {
			lost = true;
			return false;
		}

		out = db.QueryDatabase(query, false);
		if (!out.Success()) {
			lost = true;
			LogError("bot_origin_xp: [{}] failed (error {}: {})", query, out.ErrorNumber(), out.ErrorMessage());
			return false;
		}

		return true;
	}

	void Rollback()
	{
		if (begun && db.GetStatus() == DBcore::Connected) {
			db.QueryDatabase(std::string("ROLLBACK"), false);
		}
		begun = false;
	}
};

}

bool BotOriginXP::ReadCharacterModifiers(Database &tx_db, uint32_t origin_id, uint32_t zone_id, int16_t instance_version, float &exp_mod, float &aa_mod)
{
	exp_mod = 1.0f;
	aa_mod  = 1.0f;

	if (tx_db.GetStatus() != DBcore::Connected) {
		return false;
	}

	// same selection as CharacterExpModifiersRepository::GetEXPModifier, but an SQL error is an error, not "no row"
	auto r = tx_db.QueryDatabase(fmt::format(
		"SELECT `aa_modifier`, `exp_modifier` FROM `character_exp_modifiers` WHERE `character_id` = {} AND "
		"(`zone_id` = {} OR `zone_id` = 0) AND (`instance_version` = {} OR `instance_version` = -1) "
		"ORDER BY `zone_id`, `instance_version` DESC LIMIT 1", origin_id, zone_id, instance_version
	), false);
	if (!r.Success() || tx_db.GetStatus() != DBcore::Connected) {
		LogError("bot_origin_xp: character_exp_modifiers of origin {} unreadable (error {}: {})", origin_id, r.ErrorNumber(), r.ErrorMessage());
		return false;
	}

	if (r.RowCount()) {
		auto row = r.begin();
		aa_mod   = Strings::ToFloat(row[0]);
		exp_mod  = Strings::ToFloat(row[1]);
	}

	return true;
}

namespace { Database *g_forced_connection = nullptr; }

void BotOriginXP::UseConnection(Database *db)
{
	g_forced_connection = db;
}

Database *BotOriginXP::Connection()
{
	if (g_forced_connection) {
		return g_forced_connection;   // tests
	}

	static std::unique_ptr<Database> db;
	if (db && db->GetStatus() == DBcore::Connected) {
		return db.get();
	}

	db = std::make_unique<Database>();   // a failed connection is never reopened in place, see Tx::Begin
	const auto *c = EQEmuConfig::get();
	if (!c || !db->Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort, "bot origin xp")) {
		db.reset();
		return nullptr;
	}

	return db.get();
}

BotOriginXP::Outcome BotOriginXP::AwardPrivate(uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute)
{
	BOTORIGIN_HOOK(
		// a database outage for the XP award only (the rest of the zone keeps its database): nothing is sent
		if (BotOriginHook::Armed("xp_award_fail")) {
			LogInfo("BOTORIGIN_HOOK [xp_award_fail] award of origin [{}] sequence {} fails before BEGIN", origin_id, seq);
			return {};
		}
		const auto hook_started = std::chrono::steady_clock::now();
		struct HookTiming {
			uint32_t origin; uint64_t seq; std::chrono::steady_clock::time_point t0;
			~HookTiming() { LogInfo("BOTORIGIN_HOOK award timing origin [{}] seq {}: {} us", origin, seq, std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()); }
		} hook_timing{origin_id, seq, hook_started};
	)

	// the idle connection may have died: one fresh connection and a second try, but only if nothing was begun
	for (int attempt = 0; attempt < 2; attempt++) {
		auto *db = Connection();
		if (!db) {
			return {};
		}

		auto out = Award(*db, origin_id, session, holder, seq, compute);
		if (out.began || out.status != Status::Failed) {
			return out;
		}
	}

	return {};
}

bool BotOriginXP::ReadSequence(Database &db, uint32_t origin_id, uint64_t session, uint64_t &last_seq)
{
	auto r = db.QueryDatabase(fmt::format(
		"SELECT `last_xp_seq` FROM `bot_origin_state` WHERE `character_id` = {} AND `mode` = 'bot' AND `session_id` = {}",
		origin_id, session
	));
	if (!r.Success() || !r.RowCount()) {
		return false;
	}

	last_seq = Strings::ToUnsignedBigInt(r.begin()[0]);

	return true;
}

BotOriginXP::Outcome BotOriginXP::Award(
	Database &db, uint32_t origin_id, uint64_t session, uint64_t holder, uint64_t seq, const ComputeFn &compute
)
{
	Outcome out;
	Tx      tx(db);
	MySQLRequestResult r;

	if (!tx.Begin()) {
		return out;   // Failed: nothing happened (began stays false)
	}

	out.began = true;

	// 1. the state row first (lock order), then the profile
	if (!tx.Exec(fmt::format(
		"SELECT `mode`, `session_id`, `holder_id`, `handoff_ready`, `last_xp_seq` FROM `bot_origin_state` "
		"WHERE `character_id` = {} FOR UPDATE", origin_id
	), r)) {
		tx.Rollback();
		return out;
	}

	if (!r.RowCount()) {
		tx.Rollback();
		out.status = Status::Refused;
		return out;
	}

	{
		auto row = r.begin();
		const uint64_t last_seq = Strings::ToUnsignedBigInt(row[4]);

		if (std::string(row[0]) != "bot" || Strings::ToUnsignedBigInt(row[1]) != session ||
			Strings::ToUnsignedBigInt(row[2]) != holder || Strings::ToInt(row[3]) != 0) {
			tx.Rollback();
			out.status = Status::Refused;
			return out;
		}

		if (seq == last_seq) {
			// already committed by an earlier, unconfirmed attempt: hand back the stored progression for the rebuild
			if (!tx.Exec(fmt::format("SELECT {} FROM `character_data` WHERE `id` = {}", kProfileColumns, origin_id), r) || !r.RowCount()) {
				tx.Rollback();
				return out;   // Failed: ask again
			}
			out.award.after = ParseProfile(r.begin());
			tx.Rollback();
			out.status = Status::Replay;
			return out;
		}

		if (seq != last_seq + 1) {
			tx.Rollback();
			out.status = Status::Refused;
			return out;
		}
	}

	if (!tx.Exec(fmt::format("SELECT {} FROM `character_data` WHERE `id` = {} FOR UPDATE", kProfileColumns, origin_id), r) || !r.RowCount()) {
		tx.Rollback();
		return out;
	}

	const auto s = ParseProfile(r.begin());

	const auto result = compute(s, db);
	if (result.kind != ComputeResult::Kind::Award || db.GetStatus() != DBcore::Connected) {
		tx.Rollback();
		if (result.kind == ComputeResult::Kind::Skip) {
			out.status = Status::Skipped;
		}
		return out;
	}

	const auto &award = result.award;

	// 2. targeted writes: only the XP columns, only when something changed
	if (award.changed) {
		if (!tx.Exec(fmt::format(
			"UPDATE `character_data` SET `exp` = {}, `aa_exp` = {}, `aa_points` = {}, `level` = {}, `level2` = {}, "
			"`points` = {}, `e_percent_to_aa` = {} WHERE `id` = {}",
			award.after.exp, award.after.aa_exp, award.after.aa_points, award.after.level, award.after.level2,
			award.after.points, award.after.per_aa, origin_id
		), r) || r.RowsAffected() != 1) {
			tx.Rollback();
			return out;
		}
	}

	if (!tx.Exec(fmt::format(
		"UPDATE `bot_origin_state` SET `last_xp_seq` = {} WHERE `character_id` = {} AND `mode` = 'bot' AND `session_id` = {}",
		seq, origin_id, session
	), r) || r.RowsAffected() != 1) {
		tx.Rollback();
		return out;
	}

	// 3. COMMIT: from here on a failure is not proof that nothing happened
	if (db.GetStatus() != DBcore::Connected) {
		tx.Rollback();
		return out;   // still before COMMIT, the transaction died with the connection
	}

	BOTORIGIN_HOOK(
		if (const int ms = BotOriginHook::Int("xp_latency_ms", 0)) {
			std::this_thread::sleep_for(std::chrono::milliseconds(ms));   // database latency inside the open transaction
		}
		// not committed, and the caller cannot know it: ROLLBACK instead of COMMIT, reported as an unanswered COMMIT
		if (BotOriginHook::Take("xp_commit_rollback_lost")) {
			db.QueryDatabase(std::string("ROLLBACK"), false);
			LogInfo("BOTORIGIN_HOOK [xp_commit_rollback_lost] origin [{}] sequence {}: rolled back, reported as unanswered COMMIT", origin_id, seq);
			out.status = Status::Unclear;
			return out;
		}
	)

	auto commit = db.QueryDatabase(std::string("COMMIT"), false);

	BOTORIGIN_HOOK(
		// committed for real, only the answer is lost
		if (commit.Success() && BotOriginHook::Take("xp_commit_ack_lost")) {
			LogInfo("BOTORIGIN_HOOK [xp_commit_ack_lost] origin [{}] sequence {}: COMMIT applied, its answer dropped", origin_id, seq);
			out.status = Status::Unclear;
			return out;
		}
	)

	if (!commit.Success()) {
		LogError("bot_origin_xp: COMMIT for origin {} sequence {} not confirmed (error {}: {})", origin_id, seq, commit.ErrorNumber(), commit.ErrorMessage());
		out.status = Status::Unclear;
		return out;
	}

	out.status = Status::Ok;
	out.award  = award;

	return out;
}

bool BotOriginXP::Ledger::Queue(const Kill &kill, const Hooks &h)
{
	if (m_queue.size() >= kMaxQueued) {
		Process(h);   // drain first: the bound must never drop a kill that could still be booked
	}

	if (m_queue.size() >= kMaxQueued) {
		h.tell(fmt::format("{} unbooked XP shares are waiting: this kill is NOT booked (hard bound)", kMaxQueued));
		return false;
	}

	m_queue.push_back(kill);

	if (m_queue.size() == kWarnQueued && !m_overflow) {
		m_overflow = true;
		h.tell(fmt::format("{} unbooked XP shares are waiting for the database", kWarnQueued));
	}

	Process(h);

	return true;
}

void BotOriginXP::Ledger::RunRebuild(const Hooks &h)
{
	if (!m_rebuild_level || m_rebuilding) {
		return;   // a hook of the running rebuild called back in: the outer rebuild finishes it
	}

	m_rebuilding = true;
	const bool done = h.rebuild(m_rebuild_level);
	m_rebuilding = false;

	if (done) {
		m_rebuild_level = 0;
	}
}

bool BotOriginXP::Ledger::Process(const Hooks &h)
{
	RunRebuild(h);

	while (!m_queue.empty() && !m_off) {
		if (!m_seq_known) {
			if (!h.read_sequence(m_seq)) {
				if (!m_told) {
					m_told = true;
					h.tell("last_xp_seq unreadable (botorigin_xp.sql applied? database down?); XP shares wait in the queue");
				}
				return false;
			}
			m_seq_known = true;
		}

		if (!Book(m_queue.front(), h)) {
			return false;
		}
	}

	if (m_queue.empty()) {
		m_told     = false;
		m_overflow = false;
	}

	return m_queue.empty() && !m_rebuild_level;
}

// One share, one transaction. true: done with it (booked, replayed or deliberately skipped) and REMOVED from the queue
// before any hook runs: a hook (a level event that camps the bot) may re-enter the ledger and must not see this share.
bool BotOriginXP::Ledger::Book(const Kill &kill, const Hooks &h)
{
	const uint64_t seq = m_seq + 1;
	const auto out     = h.award(seq, kill);

	switch (out.status) {
		case Status::Ok:
		case Status::Replay: {
			const Kill done = kill;   // `kill` refers to the queue front
			m_seq           = seq;
			m_told          = false;
			m_queue.pop_front();
			h.booked(done, out, seq);
			Committed(out.award.after.level, h);
			return true;
		}
		case Status::Skipped:
			m_queue.pop_front();
			h.tell("leadership XP applies to the origin as group/raid leader and is not supported for a linked bot: this kill's XP is not booked");
			return true;
		case Status::Refused:
			m_off = true;
			h.tell(fmt::format("the state row of the origin refused the XP award (session/holder/sequence); {} XP share(s) cannot be booked, camp and respawn the bot", m_queue.size()));
			return false;
		default:
			if (!m_told) {
				m_told = true;
				h.tell(fmt::format("XP award sequence {} {}; the shares wait in the queue and are retried", seq,
					out.status == Status::Unclear ? "has an unconfirmed commit" : "failed"));
			}
			return false;
	}
}

void BotOriginXP::Ledger::Committed(uint8_t level, const Hooks &h)
{
	m_rebuild_level = level;
	RunRebuild(h);
}

bool BotOriginXP::Ledger::Flush(const Hooks &h)
{
	for (int attempt = 0; attempt < 3 && !Process(h); attempt++) {
	}

	return m_queue.empty() || m_off;
}

BotOriginXP::ComputeResult BotOriginXP::ComputeKill(const Ledger::Kill &kill, uint32_t origin_id, const Experience::StoredProgression &s, Database &tx_db)
{
	ComputeResult res;

	// the level span of Group/Raid::SplitExp, with the origin's stored level
	const int32 diff = s.level - kill.highest_level;
	int32 max_diff   = -(s.level * 15 / 10 - s.level);
	if (max_diff > -5) {
		max_diff = -5;
	}

	if (diff < max_diff) {   // outside the level span: the sequence is consumed, the profile stays
		res.kind  = ComputeResult::Kind::Award;
		res.award = Experience::KillAward{.after = s, .levels_before = s.level};
		return res;
	}

	auto role = kill.role;   // the roles of the kill, not of the moment of booking
	role.leadership_active = s.leadership_active;
	if (Experience::LeadershipConApplies(kill.con) && Experience::LeadershipWouldApply(role)) {
		res.kind = ComputeResult::Kind::Skip;
		return res;
	}

	const uint64 cap   = (s.level + 3) * (s.level + 3) * 75 * 35 / 10;
	const uint64 share = cap < kill.pool ? cap : kill.pool;

	float exp_mod = 1.0f, aa_mod = 1.0f;
	if (kill.character_mods && !ReadCharacterModifiers(tx_db, origin_id, kill.zone_id, kill.instance_version, exp_mod, aa_mod)) {
		return res;   // Kind::Error: nothing is committed
	}

	Experience::ZoneContext z{};
	z.zone_exp_multiplier = kill.zone_exp_multiplier;
	z.hotzone             = kill.hotzone;
	if (kill.level_mods && kill.level_exp_mod && s.level < kill.level_exp_mod->size()) {
		z.level_exp_mod    = (*kill.level_exp_mod)[s.level].first;
		z.level_aa_exp_mod = (*kill.level_exp_mod)[s.level].second;
	}
	if (kill.character_mods) {
		z.character_exp_mod    = exp_mod;
		z.character_aa_exp_mod = aa_mod;
	}

	res.kind  = ComputeResult::Kind::Award;
	res.award = Experience::AwardKill(s, z, share, kill.con, [&s](uint16 l) { return Experience::ExpForLevel(l, s.base_race, s.class_id); });
	return res;
}

namespace {

struct Orphan {
	uint64_t                session;
	BotOriginXP::Ledger     ledger;
	std::function<bool(Database &)> release;
};

std::map<uint32_t, Orphan> g_orphans;

BotOriginXP::Ledger::Hooks OrphanHooks(Database &main_db, uint32_t origin_id, uint64_t session)
{
	BotOriginXP::Ledger::Hooks h;
	h.read_sequence = [&main_db, origin_id, session](uint64_t &seq) { return BotOriginXP::ReadSequence(main_db, origin_id, session, seq); };
	h.rebuild       = [](uint8_t) { return true; };   // the bot is gone: nothing to rebuild
	h.tell          = [origin_id](const std::string &t) { LogError("orphaned XP ledger of origin [{}]: {}", origin_id, t); };
	h.booked        = [origin_id](const BotOriginXP::Ledger::Kill &k, const BotOriginXP::Outcome &o, uint64_t seq) {
		LogInfo("orphaned XP ledger of origin [{}]: seq {} pool {} -> exp {} level {}", origin_id, seq, k.pool, o.award.after.exp, o.award.after.level);
	};
	h.award = [origin_id, session](uint64_t seq, const BotOriginXP::Ledger::Kill &kill) {
		return BotOriginXP::AwardPrivate(origin_id, session, BotOriginState::HolderId(), seq,
			[origin_id, &kill](const Experience::StoredProgression &s, Database &tx_db) { return BotOriginXP::ComputeKill(kill, origin_id, s, tx_db); });
	};
	return h;
}

}

void BotOriginXP::AdoptOrphan(uint32_t origin_id, uint64_t session, Ledger &&ledger, std::function<bool(Database &)> release)
{
	LogError("XP ledger of origin [{}] outlives its bot with {} unbooked share(s): the character stays reserved until they are booked", origin_id, ledger.Pending());
	g_orphans[origin_id] = Orphan{session, std::move(ledger), std::move(release)};
}

void BotOriginXP::ProcessOrphans(Database &main_db)
{
	for (auto it = g_orphans.begin(); it != g_orphans.end();) {
		auto &o = it->second;
		o.ledger.Flush(OrphanHooks(main_db, it->first, o.session));

		if (o.ledger.Persisted() || o.ledger.IsOff()) {
			if (o.ledger.Persisted() && !(o.release ? o.release(main_db) : BotOriginState::ReleaseBot(main_db, it->first, o.session, false))) {
				LogError("orphaned XP ledger of origin [{}]: booked, but the release of bot_origin_state failed", it->first);
			}
			it = g_orphans.erase(it);
		} else {
			++it;
		}
	}
}

size_t BotOriginXP::OrphanCount()
{
	return g_orphans.size();
}
