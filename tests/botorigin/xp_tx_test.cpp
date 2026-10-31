// nS-botorigin5: the REAL BotOriginXP::Award (zone/bot_origin_xp.cpp) against a scratch MariaDB schema (never the live DB).
//   xp_tx_test host port user password schema
// Covers: commit, sequence replay/gap, wrong session/holder/mode/handoff, lost connection mid-transaction (no retry, nothing
// applied), missing profile row (rollback), no clobber of other columns, two connections racing for the same sequence,
// and that the written values equal Experience::AwardKill. Exit 0 = all passed.
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <atomic>
#include <vector>
#include <string>

#include "common/database.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/bot_origin_xp.h"
#include "common/bot_origin_state.h"
#include "common/features.h"
#include "zone/experience.h"
#include <fmt/format.h>

static int g_fail = 0, g_pass = 0;
#define CHECK(c, msg) do { if (c) { g_pass++; } else { g_fail++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, msg); } } while (0)

static std::string Q1(Database &db, const std::string &q)
{
	auto r = db.QueryDatabase(q);
	if (!r.Success() || !r.RowCount()) return "";
	return r.begin()[0];
}

static void Exec(Database &db, const std::string &q)
{
	auto r = db.QueryDatabase(q);
	if (!r.Success()) { fprintf(stderr, "setup failed: %s (%s)\n", q.c_str(), r.ErrorMessage().c_str()); exit(2); }
}

static const uint32 ORIGIN = 7001;
static const uint64 SESSION = 4242, HOLDER = 99;

static void Reset(Database &db, uint32 level = 50, uint32 exp = Experience::ExpForLevel(50, 1, 1) + 1000)
{
	Exec(db, "DELETE FROM bot_origin_state"); Exec(db, "DELETE FROM character_data");
	Exec(db, fmt::format("INSERT INTO character_data (id, name, level, level2, race, class, exp, exp_enabled, aa_exp, aa_points, aa_points_spent, e_percent_to_aa, points, x, y, z, platinum, mana, zone_id, leadership_exp_on) "
		"VALUES ({}, 'Origin', {}, {}, 1, 1, {}, 1, 1000, 3, 50, 25, 7, 11.5, 22.5, 33.5, 123, 77, 25, 0)", ORIGIN, level, level, exp));
	Exec(db, fmt::format("INSERT INTO bot_origin_state (character_id, mode, controller_id, session_id, holder_id, handoff_ready, last_xp_seq) VALUES ({}, 'bot', 5, {}, {}, 0, 0)", ORIGIN, SESSION, HOLDER));
}

static Experience::KillAward Compute(const Experience::StoredProgression &s, uint64 share, uint8 con)
{
	Experience::ZoneContext z{}; z.zone_exp_multiplier = 1.0f;
	return Experience::AwardKill(s, z, share, con, [&s](uint16 l) { return Experience::ExpForLevel(l, s.base_race, s.class_id); });
}

static BotOriginXP::ComputeFn Fn(uint64 share)
{
	return [share](const Experience::StoredProgression &s, Database &) {
		BotOriginXP::ComputeResult r; r.kind = BotOriginXP::ComputeResult::Kind::Award; r.award = Compute(s, share, 0xFF); return r;
	};
}

static std::string Snapshot(Database &db)
{
	auto r = db.QueryDatabase(fmt::format("SELECT CONCAT_WS('|', level, level2, exp, aa_exp, aa_points, aa_points_spent, e_percent_to_aa, points, name, x, y, z, platinum, mana, zone_id, race, class, exp_enabled) FROM character_data WHERE id = {}", ORIGIN));
	return r.RowCount() ? r.begin()[0] : "";
}
static std::string Others(Database &db)   // everything the XP award must never touch
{
	auto r = db.QueryDatabase(fmt::format("SELECT CONCAT_WS('|', aa_points_spent, name, x, y, z, platinum, mana, zone_id, race, class) FROM character_data WHERE id = {}", ORIGIN));
	return r.RowCount() ? r.begin()[0] : "";
}

int main(int argc, char **argv)
{
	if (argc < 6) { fprintf(stderr, "usage: %s host port user pw schema\n", argv[0]); return 2; }
	RuleManager::Instance()->ResetRules();
	auto connect = [&](Database &d) { return d.Connect(argv[1], argv[3], argv[4], argv[5], atoi(argv[2])); };
	Database db, admin; if (!connect(db) || !connect(admin)) return 2;

	Exec(admin, "DROP TABLE IF EXISTS bot_origin_state"); Exec(admin, "DROP TABLE IF EXISTS character_data");
	Exec(admin, "CREATE TABLE bot_origin_state (character_id INT UNSIGNED PRIMARY KEY, mode ENUM('idle','client','bot') NOT NULL DEFAULT 'idle', controller_id INT UNSIGNED NOT NULL DEFAULT 0, session_id BIGINT UNSIGNED NOT NULL DEFAULT 0, holder_id BIGINT UNSIGNED NOT NULL DEFAULT 0, handoff_ready TINYINT(1) NOT NULL DEFAULT 0, dead_until INT UNSIGNED NOT NULL DEFAULT 0, recovery_pending TINYINT(1) NOT NULL DEFAULT 0, last_xp_seq BIGINT UNSIGNED NOT NULL DEFAULT 0) ENGINE=InnoDB");
	Exec(admin, "CREATE TABLE character_data (id INT UNSIGNED PRIMARY KEY, name VARCHAR(64), level INT, level2 INT, race INT, class INT, exp INT UNSIGNED, exp_enabled TINYINT, aa_exp INT UNSIGNED, aa_points INT UNSIGNED, aa_points_spent INT UNSIGNED, e_percent_to_aa INT UNSIGNED, points INT UNSIGNED, x FLOAT, y FLOAT, z FLOAT, platinum INT, mana INT, zone_id INT, leadership_exp_on TINYINT NOT NULL DEFAULT 0) ENGINE=InnoDB");

	const uint64 share = 900'000'000;   // large enough to level (and to pass an AA point)
	Experience::StoredProgression base{}; base.exp_enabled = true; base.level = 50; base.level2 = 50; base.base_race = 1; base.class_id = 1;
	base.exp = Experience::ExpForLevel(50, 1, 1) + 1000; base.aa_exp = 1000; base.aa_points = 3; base.aa_points_spent = 50; base.per_aa = 25; base.points = 7;

	// --- 1. commit: values equal the shared core, nothing else touched, sequence advanced
	Reset(db);
	const auto others_before = Others(db);
	auto ref = Compute(base, share, 0xFF);
	auto out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Ok, "award commits");
	CHECK(ref.changed, "reference award changes something");
	CHECK(Q1(db, fmt::format("SELECT exp FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.exp), "exp equals AwardKill");
	CHECK(Q1(db, fmt::format("SELECT aa_exp FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.aa_exp), "aa_exp equals AwardKill");
	CHECK(Q1(db, fmt::format("SELECT aa_points FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.aa_points), "aa_points equals AwardKill");
	CHECK(Q1(db, fmt::format("SELECT level FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.level), "level equals AwardKill");
	CHECK(Q1(db, fmt::format("SELECT points FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.points), "points equals AwardKill");
	CHECK(Others(db) == others_before, "no clobber: position/platinum/mana/zone/name/race/class/aa_points_spent untouched");
	CHECK(Q1(db, fmt::format("SELECT last_xp_seq FROM bot_origin_state WHERE character_id={}", ORIGIN)) == "1", "sequence advanced to 1");
	printf("committed: level %u -> %u, exp %u, aa_points %u -> %u\n", base.level, ref.after.level, ref.after.exp, base.aa_points, ref.after.aa_points);

	// --- 2. replay of the same sequence: nothing again; gap: refused
	const auto after1 = Snapshot(db);
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Replay, "same sequence is a replay");
	CHECK(Snapshot(db) == after1, "replay changes nothing");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 3, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Refused, "sequence gap is refused");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 0, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Refused, "an old sequence is refused");
	CHECK(Snapshot(db) == after1, "refusals change nothing");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 2, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Ok, "next sequence commits");
	CHECK(Snapshot(db) != after1, "second award changed the profile");

	// --- 3. wrong session / holder / mode / handoff
	struct Case { const char *name; const char *sql; uint64 session, holder; };
	const Case cases[] = {
		{"wrong session", "", SESSION + 1, HOLDER},
		{"wrong holder", "", SESSION, HOLDER + 1},
		{"mode client", "UPDATE bot_origin_state SET mode='client'", SESSION, HOLDER},
		{"mode idle", "UPDATE bot_origin_state SET mode='idle'", SESSION, HOLDER},
		{"handoff ready", "UPDATE bot_origin_state SET handoff_ready=1", SESSION, HOLDER},
	};
	for (const auto &c : cases) {
		Reset(db); if (*c.sql) Exec(db, c.sql);
		const auto before = Snapshot(db);
		out = BotOriginXP::Award(db, ORIGIN, c.session, c.holder, 1, Fn(share));
		CHECK(out.status == BotOriginXP::Status::Refused, c.name);
		CHECK(Snapshot(db) == before && Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "0", c.name);
	}
	Reset(db); Exec(db, "DELETE FROM bot_origin_state");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Refused, "no state row");

	// --- 4. missing profile row -> rollback, Failed, sequence untouched
	Reset(db); Exec(db, fmt::format("DELETE FROM character_data WHERE id={}", ORIGIN));
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Failed, "missing character row fails");
	CHECK(Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "0", "sequence untouched after failure");

	// --- 5. XP disabled / gray con: committed with the sequence, profile identical
	Reset(db); Exec(db, "UPDATE character_data SET exp_enabled=0");
	auto b = Snapshot(db);
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Ok && Snapshot(db) == b && Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "1", "XP off: sequence consumed, profile unchanged");

	// --- 6. connection lost mid-transaction (after both rows are locked): retry is OFF, nothing is applied
	Reset(db);
	b = Snapshot(db);
	Database victim_db; connect(victim_db);
	out = BotOriginXP::Award(victim_db, ORIGIN, SESSION, HOLDER, 1, [&](const Experience::StoredProgression &s, Database &) {
		// kill the connection that holds the transaction (every other connection of this schema)
		auto r = admin.QueryDatabase("SELECT id FROM information_schema.processlist WHERE db='scratch' AND id <> CONNECTION_ID()");
		for (auto row = r.begin(); row != r.end(); ++row) {
			admin.QueryDatabase(fmt::format("KILL {}", row[0]));
		}
		BotOriginXP::ComputeResult cr; cr.kind = BotOriginXP::ComputeResult::Kind::Award; cr.award = Compute(s, share, 0xFF); return cr;
	});
	CHECK(out.status == BotOriginXP::Status::Failed && out.began, "a lost connection mid-transaction fails the award");
	Database check; connect(check);
	CHECK(Snapshot(check) == b, "lost connection: profile unchanged (the retry did not apply the UPDATE in autocommit)");
	CHECK(Q1(check, "SELECT last_xp_seq FROM bot_origin_state") == "0", "lost connection: sequence unchanged");
	// the dead Database object is never reused (BotOriginXP::Connection replaces it); a fresh one commits the same sequence
	Database db2; connect(db2);
	out = BotOriginXP::Award(db2, ORIGIN, SESSION, HOLDER, 1, Fn(share));
	CHECK(out.status == BotOriginXP::Status::Ok, "after the lost connection the same sequence commits on a fresh connection");

	// --- 7. two connections race for the same sequence: exactly one commits, the other replays; XP credited once
	Database chk2; connect(chk2);
	int both_ok = 0, exactly_one = 0;
	for (int round = 0; round < 40; round++) {
		Reset(chk2);
		Database a, c; connect(a); connect(c);
		std::atomic<int> oks{0}, replays{0}, other{0};
		auto run = [&](Database &d) {
			auto o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, Fn(share));
			if (o.status == BotOriginXP::Status::Ok) oks++; else if (o.status == BotOriginXP::Status::Replay) replays++; else other++;
		};
		std::thread t1(run, std::ref(a)), t2(run, std::ref(c)); t1.join(); t2.join();
		if (oks == 2) both_ok++;
		if (oks == 1 && replays == 1) exactly_one++;
		CHECK(Q1(chk2, fmt::format("SELECT exp FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.exp), "race: exp credited exactly once");
	}
	CHECK(both_ok == 0 && exactly_one == 40, "race: 40 rounds, always exactly one commit and one replay");

	// ===== fixes after review (Sol R1-R6) =====
	auto lk = [&](BotOriginXP::ComputeResult::Kind k) { return [k](const Experience::StoredProgression &s, Database &) { BotOriginXP::ComputeResult r; r.kind = k; r.award = Compute(s, 900'000'000, 0xFF); return r; }; };

	// R3: a compute error (e.g. an unreadable character modifier) commits nothing and consumes no sequence; the same award then works
	{
		Reset(chk2); Database d; connect(d); const auto before = Snapshot(chk2);
		auto o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, lk(BotOriginXP::ComputeResult::Kind::Error));
		CHECK(o.status == BotOriginXP::Status::Failed && Snapshot(chk2) == before && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "0", "R3: compute error commits nothing");
		o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, lk(BotOriginXP::ComputeResult::Kind::Award));
		CHECK(o.status == BotOriginXP::Status::Ok, "R3: the same award works afterwards");
		// R5: the adapter's Skip (leadership limit) rolls back and consumes no sequence
		Reset(chk2); const auto b2 = Snapshot(chk2);
		o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, lk(BotOriginXP::ComputeResult::Kind::Skip));
		CHECK(o.status == BotOriginXP::Status::Skipped && Snapshot(chk2) == b2 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "0", "R5: Skip commits nothing, no sequence");
		// R4: a replay hands back the STORED profile (the rebuild uses it, no second level read)
		Reset(chk2);
		o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, Fn(900'000'000));
		o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, Fn(900'000'000));
		CHECK(o.status == BotOriginXP::Status::Replay && std::to_string(o.award.after.level) == Q1(chk2, "SELECT level FROM character_data") && o.award.after.level > 50, "R4: replay returns the stored (levelled) profile");
	}

	// R3: character modifiers are read on the transaction's connection; an SQL error is an error, a missing row is 1.0
	{
		Exec(admin, "DROP TABLE IF EXISTS character_exp_modifiers");
		Database d; connect(d); float e = 0, a = 0;
		CHECK(!BotOriginXP::ReadCharacterModifiers(d, ORIGIN, 25, 0, e, a), "R3: table missing -> read failure, not 1.0");
		Exec(admin, "CREATE TABLE character_exp_modifiers (id INT AUTO_INCREMENT PRIMARY KEY, character_id INT, zone_id INT, instance_version INT, aa_modifier FLOAT, exp_modifier FLOAT)");
		Database d2; connect(d2);
		CHECK(BotOriginXP::ReadCharacterModifiers(d2, ORIGIN, 25, 0, e, a) && e == 1.0f && a == 1.0f, "R3: no row -> 1.0 / 1.0");
		Exec(admin, fmt::format("INSERT INTO character_exp_modifiers (character_id, zone_id, instance_version, aa_modifier, exp_modifier) VALUES ({}, 0, -1, 0.5, 1.5), ({}, 25, 0, 0.25, 2.0)", ORIGIN, ORIGIN));
		CHECK(BotOriginXP::ReadCharacterModifiers(d2, ORIGIN, 25, 0, e, a) && e == 1.5f && a == 0.5f, "R3: same selection as CharacterExpModifiersRepository::GetEXPModifier (ORDER BY zone_id ascending: the global row first)");
		CHECK(BotOriginXP::ReadCharacterModifiers(d2, ORIGIN, 77, 0, e, a) && e == 1.5f && a == 0.5f, "R3: the global row applies elsewhere");
	}

	// ===== the ledger (queue, sequence, rebuild) with the REAL award on the scratch DB =====
	struct Rig {
		Database &db_a; uint64 session = SESSION; uint64 award_session = 0; bool fail_awards = false; bool unclear_next = false; bool seq_fail = false;
		int rebuild_calls = 0; bool rebuild_ok = true; uint8 last_rebuilt = 0; std::vector<std::string> told; std::vector<std::pair<uint64, uint8>> booked;
		BotOriginXP::Ledger::Hooks hooks()
		{
			BotOriginXP::Ledger::Hooks h;
			h.read_sequence = [this](uint64_t &seq) { if (seq_fail) return false; return BotOriginXP::ReadSequence(db_a, ORIGIN, session, seq); };
			h.rebuild = [this](uint8_t level) { rebuild_calls++; if (!rebuild_ok) return false; last_rebuilt = level; return true; };
			h.tell = [this](const std::string &t) { told.push_back(t); };
			h.booked = [this](const BotOriginXP::Ledger::Kill &k, const BotOriginXP::Outcome &o, uint64_t seq) { booked.push_back({seq, o.award.after.level}); (void)k; };
			h.award = [this](uint64_t seq, const BotOriginXP::Ledger::Kill &k) {
				if (fail_awards) { BotOriginXP::Outcome o; o.status = BotOriginXP::Status::Failed; return o; }
				if (unclear_next) {   // commit really happens, the caller just never learns it
					unclear_next = false;
					auto done = BotOriginXP::Award(db_a, ORIGIN, award_session ? award_session : session, HOLDER, seq, [k](const Experience::StoredProgression &s, Database &) {
						BotOriginXP::ComputeResult r; r.kind = BotOriginXP::ComputeResult::Kind::Award; r.award = Compute(s, k.pool, k.con); return r; });
					(void)done;
					BotOriginXP::Outcome o; o.status = BotOriginXP::Status::Unclear; return o;
				}
				return BotOriginXP::Award(db_a, ORIGIN, award_session ? award_session : session, HOLDER, seq, [k](const Experience::StoredProgression &s, Database &) {
					BotOriginXP::ComputeResult r; r.kind = BotOriginXP::ComputeResult::Kind::Award; r.award = Compute(s, k.pool, k.con); return r; });
			};
			return h;
		}
	};
	auto exp_of = [&]() { return Q1(chk2, fmt::format("SELECT exp FROM character_data WHERE id={}", ORIGIN)); };
	const uint64 pool = 40'000'000;

	// R2: kills during a failure are all kept and booked in order after recovery; nothing is dropped
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led;
		rig.fail_awards = true;
		for (int i = 0; i < 6; i++) led.Queue({pool, 50, 0xFF}, rig.hooks());
		CHECK(led.Pending() == 6 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "0", "R2: six kills during the failure are all queued, nothing booked");
		CHECK(rig.told.size() == 1, "R2: the controller is told once, not per kill");
		rig.fail_awards = false;
		CHECK(led.Process(rig.hooks()) && led.Pending() == 0, "R2: recovery books the whole queue");
		CHECK(Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "6" && rig.booked.size() == 6 && rig.booked.front().first == 1 && rig.booked.back().first == 6, "R2: six sequences, in order");
		// the same six kills booked directly give the same profile (order and the stored-level cap are deterministic)
		const auto with_failure = Snapshot(chk2);
		Reset(chk2); Rig rig2{d}; BotOriginXP::Ledger led2;
		for (int i = 0; i < 6; i++) led2.Queue({pool, 50, 0xFF}, rig2.hooks());
		CHECK(Snapshot(chk2) == with_failure, "R2: delayed booking equals immediate booking");
	}

	// R2: an unconfirmed commit at a level change: the next attempt replays (no double XP), the rebuild uses the stored level
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led;
		rig.unclear_next = true;
		led.Queue({900'000'000, 50, 0xFF}, rig.hooks());
		const auto after_commit = exp_of();
		CHECK(led.Pending() == 1 && rig.rebuild_calls == 0, "R2: unclear -> still queued, not rebuilt yet");
		led.Queue({pool, 50, 0xFF}, rig.hooks());   // next kill: the first one is asked again first (replay), then the second is booked
		CHECK(led.Pending() == 0 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "2", "R2: replay then the next share, sequences 1 and 2");
		CHECK(rig.booked.size() == 2 && rig.booked[0].first == 1 && rig.booked[1].first == 2, "R2: booked once each");
		CHECK(rig.last_rebuilt == std::stoi(Q1(chk2, "SELECT level FROM character_data")) && rig.last_rebuilt > 50, "R4: the rebuild got the committed level");
		CHECK(exp_of() != after_commit, "R2: the second share was booked on top of the first");
	}

	// R4: a failed rebuild stays pending and is retried; it is not forgotten by the next, level-less award
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led; rig.rebuild_ok = false;
		led.Queue({900'000'000, 50, 0xFF}, rig.hooks());
		CHECK(led.Pending() == 0 && led.NeedsWork() && rig.last_rebuilt == 0, "R4: booked, rebuild failed -> still pending work");
		led.Queue({1000, 50, 0xFF}, rig.hooks());
		CHECK(led.NeedsWork() && rig.rebuild_calls >= 3, "R4: the rebuild is retried with every pass");
		rig.rebuild_ok = true;
		CHECK(led.Process(rig.hooks()) && !led.NeedsWork() && rig.last_rebuilt > 50, "R4: succeeds later, then done");
	}

	// R1: Flush before a release: failure leaves the shares (the caller must not release); recovery lets it go
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led;
		rig.fail_awards = true;
		led.Queue({pool, 50, 0xFF}, rig.hooks()); led.Queue({pool, 50, 0xFF}, rig.hooks());
		CHECK(!led.Flush(rig.hooks()) && led.Pending() == 2, "R1: database failing -> Flush is false, the share stays (no release)");
		rig.fail_awards = false;
		CHECK(led.Flush(rig.hooks()) && led.Pending() == 0 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "2", "R1: after recovery Flush books everything, release allowed");
		// refused (session lost): permanent, Flush returns true because the row is no longer ours; told
		Reset(chk2); Rig rig3{d}; BotOriginXP::Ledger led3; rig3.award_session = SESSION + 7;
		led3.Queue({pool, 50, 0xFF}, rig3.hooks());
		CHECK(led3.IsOff() && led3.Flush(rig3.hooks()), "R1: a refused ledger is off and does not block");
	}

	// R2: the sequence could not be read at first: shares wait, nothing is lost, and the first kill is not skipped
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led; rig.seq_fail = true;
		led.Queue({pool, 50, 0xFF}, rig.hooks());
		CHECK(led.Pending() == 1 && !led.IsOff(), "R2: unreadable sequence -> queued, not switched off");
		rig.seq_fail = false;
		CHECK(led.Process(rig.hooks()) && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "1", "R2: booked once the sequence is readable");
	}

	// F2: the old 500 bound is gone: 600 kills during an outage are all kept and booked afterwards
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led; rig.fail_awards = true;
		bool all = true; for (int i = 0; i < 600; i++) all = all && led.Queue({1000, 50, 0xFF}, rig.hooks());
		CHECK(all && led.Pending() == 600, "F2: 600 shares kept during the outage (no drop at 500)");
		rig.fail_awards = false;
		CHECK(led.Process(rig.hooks()) && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "600", "F2: all 600 booked afterwards");
	}

	// F1: a rebuild hook that calls back into the ledger (a level event camping the bot) books nothing twice
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led;
		auto h = rig.hooks();
		int reentered = 0; bool inner_flush = false;
		h.rebuild = [&](uint8_t level) { reentered++; rig.last_rebuilt = level; inner_flush = led.Flush(rig.hooks()); led.Queue({1000, 50, 0xFF}, rig.hooks()); return true; };
		led.Queue({900'000'000, 50, 0xFF}, h);   // levels up -> rebuild -> re-enters Flush and Queue
		CHECK(reentered >= 1, "F1: the rebuild hook ran");
		CHECK(Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == std::to_string(rig.booked.size()), "F1: sequence == number of booked shares (no kill committed twice)");
		CHECK(rig.booked.size() == 2 && rig.booked[0].first == 1 && rig.booked[1].first == 2, "F1: exactly the two kills, sequences 1 and 2");
		CHECK(inner_flush && led.Pending() == 0, "F1: queue consistent after the re-entrant call");
		// two kills queued, the first one's rebuild camps (Flush) while the second is still queued: booked once each
		Reset(chk2); Rig rig2{d}; BotOriginXP::Ledger led2; rig2.fail_awards = true;
		led2.Queue({900'000'000, 50, 0xFF}, rig2.hooks()); led2.Queue({1000, 50, 0xFF}, rig2.hooks());
		rig2.fail_awards = false;
		auto h2 = rig2.hooks(); h2.rebuild = [&](uint8_t) { led2.Flush(rig2.hooks()); return true; };
		CHECK(led2.Process(h2) && led2.Pending() == 0 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "2" && rig2.booked.size() == 2, "F1: re-entrant Flush from the rebuild: exactly two commits");
	}

	// F2: a ledger outliving its bot (camp/zoning/death with an unbookable queue) keeps booking and then releases
	{
		Reset(chk2); Database d, main_db; connect(d); connect(main_db);
		BotOriginXP::UseConnection(&d);
		BotOriginXP::Ledger led; Rig rig{d}; rig.fail_awards = true;
		for (int i = 0; i < 3; i++) led.Queue({900'000'000, 50, 0xFF}, rig.hooks());
		CHECK(!led.Flush(rig.hooks()), "F2: the bot's flush fails -> its ledger is handed on");
		Exec(chk2, fmt::format("UPDATE bot_origin_state SET holder_id={}", (unsigned long long)BotOriginState::HolderId()));   // orphans act as this process
		BotOriginXP::AdoptOrphan(ORIGIN, SESSION, std::move(led));
		CHECK(BotOriginXP::OrphanCount() == 1 && Q1(chk2, "SELECT mode FROM bot_origin_state") == "bot", "F2: reservation still held while orphaned");
		// the connection is unusable: stays
		Database dead; BotOriginXP::UseConnection(&dead);
		BotOriginXP::ProcessOrphans(main_db);
		CHECK(BotOriginXP::OrphanCount() == 1 && Q1(chk2, "SELECT mode FROM bot_origin_state") == "bot" && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "0", "F2: no connection -> nothing booked, still reserved");
		BotOriginXP::UseConnection(&d);
		BotOriginXP::ProcessOrphans(main_db);
		CHECK(BotOriginXP::OrphanCount() == 0 && Q1(chk2, "SELECT last_xp_seq FROM bot_origin_state") == "3", "F2: recovery books all three shares");
		CHECK(Q1(chk2, "SELECT mode FROM bot_origin_state") == "idle", "F2: and then releases the character");
		BotOriginXP::UseConnection(nullptr);
	}

	// F3: a share is booked with the context of the KILL, not of the moment of booking
	{
		Reset(chk2); Database d; connect(d);
		BotOriginXP::Ledger::Kill k; k.pool = 40'000'000; k.highest_level = 50; k.con = ConsiderColor::White;
		auto stored = [&]() { auto r = chk2.QueryDatabase(fmt::format("SELECT level, level2, race, class, exp, exp_enabled, aa_exp, aa_points, aa_points_spent, e_percent_to_aa, points, leadership_exp_on FROM character_data WHERE id={}", ORIGIN)); Experience::StoredProgression s{}; auto row = r.begin(); s.level = Strings::ToUnsignedInt(row[0]); s.level2 = Strings::ToUnsignedInt(row[1]); s.base_race = Strings::ToUnsignedInt(row[2]); s.class_id = Strings::ToUnsignedInt(row[3]); s.exp = Strings::ToUnsignedInt(row[4]); s.exp_enabled = true; s.aa_exp = Strings::ToUnsignedInt(row[6]); s.aa_points = Strings::ToUnsignedInt(row[7]); s.aa_points_spent = Strings::ToUnsignedInt(row[8]); s.per_aa = Strings::ToUnsignedInt(row[9]); s.points = Strings::ToUnsignedInt(row[10]); s.leadership_active = Strings::ToInt(row[11]) != 0; return s; };
		auto exp_after = [&](const BotOriginXP::Ledger::Kill &kk) { auto r = BotOriginXP::ComputeKill(kk, ORIGIN, stored(), d); return r.kind == BotOriginXP::ComputeResult::Kind::Award ? (long long)r.award.after.exp : -1LL; };
		const long long plain = exp_after(k);
		auto k2 = k; k2.zone_exp_multiplier = 2.0f;
		CHECK(exp_after(k2) > plain, "F3: the zone XP multiplier of the kill is used");
		auto k3 = k; k3.hotzone = true;
		CHECK(exp_after(k3) != plain, "F3: the hotzone flag of the kill is used");
		auto k4 = k; k4.level_mods = true; k4.level_exp_mod = std::make_shared<std::vector<std::pair<float, float>>>(128, std::pair<float, float>{0.5f, 1.0f});
		RuleManager::Instance()->SetRule("Zone:LevelBasedEXPMods", "true");
		CHECK(exp_after(k4) < plain, "F3: the level XP modifier table of the kill is used");
		RuleManager::Instance()->ResetRules();
		// frozen leadership role: a leader of 6 with leadership ON in the profile is refused; the same kill with no role is booked,
		// whatever the bot's roles are at booking time
		Exec(chk2, fmt::format("UPDATE character_data SET leadership_exp_on=1 WHERE id={}", ORIGIN));
		auto k5 = k; k5.role.group_leader = true; k5.role.group_count = 6;
		CHECK(BotOriginXP::ComputeKill(k5, ORIGIN, stored(), d).kind == BotOriginXP::ComputeResult::Kind::Skip, "F3/R5: frozen leader role + leadership ON -> refused (decided with the roles of the kill)");
		CHECK(BotOriginXP::ComputeKill(k, ORIGIN, stored(), d).kind == BotOriginXP::ComputeResult::Kind::Award, "F3: no leader role at the kill -> booked");
		Exec(chk2, fmt::format("UPDATE character_data SET leadership_exp_on=0 WHERE id={}", ORIGIN));
		CHECK(BotOriginXP::ComputeKill(k5, ORIGIN, stored(), d).kind == BotOriginXP::ComputeResult::Kind::Award, "F3/R5: leader with leadership OFF keeps its XP");
		// character modifiers are read for the kill's zone, and an unreadable table is an error
		auto k6 = k; k6.character_mods = true; k6.zone_id = 25;
		RuleManager::Instance()->SetRule("Character:EnableCharacterEXPMods", "true");
		Exec(admin, "DROP TABLE IF EXISTS character_exp_modifiers");
		Database d3; connect(d3);
		CHECK(BotOriginXP::ComputeKill(k6, ORIGIN, stored(), d3).kind == BotOriginXP::ComputeResult::Kind::Error, "F3/R3: modifier table unreadable -> Error");
		RuleManager::Instance()->ResetRules();
	}

	// F4: the rebuild is "done" only when the hook says so; a persistence flush does not wait for it, an active bot does
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led;
		int fails = 2; auto h = rig.hooks(); h.rebuild = [&](uint8_t level) { rig.rebuild_calls++; if (fails-- > 0) return false; rig.last_rebuilt = level; return true; };
		led.Queue({900'000'000, 50, 0xFF}, h);
		CHECK(led.Persisted() && led.NeedsWork() && rig.last_rebuilt == 0, "F4: booked, the (AA) rebuild failed -> not done");
		CHECK(led.Flush(h) , "F4: a bot that is being removed only needs persistence");
		led.Process(h); led.Process(h);
		CHECK(!led.NeedsWork() && rig.last_rebuilt > 50, "F4: retried until the rebuild really succeeded");
	}

	// R5: the leadership decision as a table (Client::IsLeadershipEXPOn): a leader role alone must not lose XP
	{
		using R = Experience::LeadershipRole;
		R r;
		r.group_leader = true; r.group_count = 6;                                          CHECK(!Experience::LeadershipWouldApply(r), "R5: leader, leadership OFF -> applies not (XP booked)");
		r.leadership_active = true;                                                        CHECK(Experience::LeadershipWouldApply(r), "R5: group leader of 6, leadership ON -> applies");
		r.group_count = 2;                                                                 CHECK(!Experience::LeadershipWouldApply(r), "R5: leader of a group of 2 -> not");
		r = R{}; r.leadership_active = true;                                               CHECK(!Experience::LeadershipWouldApply(r), "R5: no role -> not");
		r.in_raid = true; r.raid_leader = true; r.raid_count = 18;                         CHECK(Experience::LeadershipWouldApply(r), "R5: raid leader of 18 -> applies");
		r.raid_count = 17;                                                                 CHECK(!Experience::LeadershipWouldApply(r), "R5: raid leader of 17 -> not");
		r.raid_leader = false; r.raid_group_id = 3; r.raid_group_leader = true; r.raid_group_count = 3; CHECK(Experience::LeadershipWouldApply(r), "R5: raid group leader of 3 -> applies");
		r.raid_group_id = 0xFFFFFFFF;                                                      CHECK(!Experience::LeadershipWouldApply(r), "R5: not in a raid group -> not");
		r.raid_group_id = 3; r.raid_group_leader = false;                                  CHECK(!Experience::LeadershipWouldApply(r), "R5: raid member without a group lead -> not");
	}

	printf("passed %d, failed %d\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
