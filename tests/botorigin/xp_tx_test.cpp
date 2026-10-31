// nS-botorigin5: the REAL BotOriginXP::Award (zone/bot_origin_xp.cpp) against a scratch MariaDB schema (never the live DB).
//   xp_tx_test host port user password schema
// Covers: commit, sequence replay/gap, wrong session/holder/mode/handoff, lost connection mid-transaction (no retry, nothing
// applied), missing profile row (rollback), no clobber of other columns, two connections racing for the same sequence,
// and that the written values equal Experience::AwardKill. Exit 0 = all passed.
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <atomic>
#include <string>

#include "common/database.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/bot_origin_xp.h"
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
	Exec(db, fmt::format("INSERT INTO character_data (id, name, level, level2, race, class, exp, exp_enabled, aa_exp, aa_points, aa_points_spent, e_percent_to_aa, points, x, y, z, platinum, mana, zone_id) "
		"VALUES ({}, 'Origin', {}, {}, 1, 1, {}, 1, 1000, 3, 50, 25, 7, 11.5, 22.5, 33.5, 123, 77, 25)", ORIGIN, level, level, exp));
	Exec(db, fmt::format("INSERT INTO bot_origin_state (character_id, mode, controller_id, session_id, holder_id, handoff_ready, last_xp_seq) VALUES ({}, 'bot', 5, {}, {}, 0, 0)", ORIGIN, SESSION, HOLDER));
}

static Experience::KillAward Compute(const Experience::StoredProgression &s, uint64 share, uint8 con)
{
	Experience::ZoneContext z{}; z.zone_exp_multiplier = 1.0f;
	return Experience::AwardKill(s, z, share, con, [&s](uint16 l) { return Experience::ExpForLevel(l, s.base_race, s.class_id); });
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
	Exec(admin, "CREATE TABLE character_data (id INT UNSIGNED PRIMARY KEY, name VARCHAR(64), level INT, level2 INT, race INT, class INT, exp INT UNSIGNED, exp_enabled TINYINT, aa_exp INT UNSIGNED, aa_points INT UNSIGNED, aa_points_spent INT UNSIGNED, e_percent_to_aa INT UNSIGNED, points INT UNSIGNED, x FLOAT, y FLOAT, z FLOAT, platinum INT, mana INT, zone_id INT) ENGINE=InnoDB");

	const uint64 share = 900'000'000;   // large enough to level (and to pass an AA point)
	Experience::StoredProgression base{}; base.exp_enabled = true; base.level = 50; base.level2 = 50; base.base_race = 1; base.class_id = 1;
	base.exp = Experience::ExpForLevel(50, 1, 1) + 1000; base.aa_exp = 1000; base.aa_points = 3; base.aa_points_spent = 50; base.per_aa = 25; base.points = 7;

	// --- 1. commit: values equal the shared core, nothing else touched, sequence advanced
	Reset(db);
	const auto others_before = Others(db);
	auto ref = Compute(base, share, 0xFF);
	auto out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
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
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Replay, "same sequence is a replay");
	CHECK(Snapshot(db) == after1, "replay changes nothing");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 3, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Refused, "sequence gap is refused");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 0, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Refused, "an old sequence is refused");
	CHECK(Snapshot(db) == after1, "refusals change nothing");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 2, [&](const auto &s) { return Compute(s, share, 0xFF); });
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
		out = BotOriginXP::Award(db, ORIGIN, c.session, c.holder, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
		CHECK(out.status == BotOriginXP::Status::Refused, c.name);
		CHECK(Snapshot(db) == before && Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "0", c.name);
	}
	Reset(db); Exec(db, "DELETE FROM bot_origin_state");
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Refused, "no state row");

	// --- 4. missing profile row -> rollback, Failed, sequence untouched
	Reset(db); Exec(db, fmt::format("DELETE FROM character_data WHERE id={}", ORIGIN));
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Failed, "missing character row fails");
	CHECK(Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "0", "sequence untouched after failure");

	// --- 5. XP disabled / gray con: committed with the sequence, profile identical
	Reset(db); Exec(db, "UPDATE character_data SET exp_enabled=0");
	auto b = Snapshot(db);
	out = BotOriginXP::Award(db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Ok && Snapshot(db) == b && Q1(db, "SELECT last_xp_seq FROM bot_origin_state") == "1", "XP off: sequence consumed, profile unchanged");

	// --- 6. connection lost mid-transaction (after both rows are locked): retry is OFF, nothing is applied
	Reset(db);
	b = Snapshot(db);
	Database victim_db; connect(victim_db);
	out = BotOriginXP::Award(victim_db, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) {
		// kill the connection that holds the transaction (every other connection of this schema)
		auto r = admin.QueryDatabase("SELECT id FROM information_schema.processlist WHERE db='scratch' AND id <> CONNECTION_ID()");
		for (auto row = r.begin(); row != r.end(); ++row) {
			admin.QueryDatabase(fmt::format("KILL {}", row[0]));
		}
		return Compute(s, share, 0xFF);
	});
	CHECK(out.status == BotOriginXP::Status::Failed && out.began, "a lost connection mid-transaction fails the award");
	Database check; connect(check);
	CHECK(Snapshot(check) == b, "lost connection: profile unchanged (the retry did not apply the UPDATE in autocommit)");
	CHECK(Q1(check, "SELECT last_xp_seq FROM bot_origin_state") == "0", "lost connection: sequence unchanged");
	// the dead Database object is never reused (BotOriginXP::Connection replaces it); a fresh one commits the same sequence
	Database db2; connect(db2);
	out = BotOriginXP::Award(db2, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
	CHECK(out.status == BotOriginXP::Status::Ok, "after the lost connection the same sequence commits on a fresh connection");

	// --- 7. two connections race for the same sequence: exactly one commits, the other replays; XP credited once
	Database chk2; connect(chk2);
	int both_ok = 0, exactly_one = 0;
	for (int round = 0; round < 40; round++) {
		Reset(chk2);
		Database a, c; connect(a); connect(c);
		std::atomic<int> oks{0}, replays{0}, other{0};
		auto run = [&](Database &d) {
			auto o = BotOriginXP::Award(d, ORIGIN, SESSION, HOLDER, 1, [&](const auto &s) { return Compute(s, share, 0xFF); });
			if (o.status == BotOriginXP::Status::Ok) oks++; else if (o.status == BotOriginXP::Status::Replay) replays++; else other++;
		};
		std::thread t1(run, std::ref(a)), t2(run, std::ref(c)); t1.join(); t2.join();
		if (oks == 2) both_ok++;
		if (oks == 1 && replays == 1) exactly_one++;
		CHECK(Q1(chk2, fmt::format("SELECT exp FROM character_data WHERE id={}", ORIGIN)) == std::to_string(ref.after.exp), "race: exp credited exactly once");
	}
	CHECK(both_ok == 0 && exactly_one == 40, "race: 40 rounds, always exactly one commit and one replay");

	printf("passed %d, failed %d\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
