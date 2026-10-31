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

	// queue bound: the 501st share is refused loudly
	{
		Reset(chk2); Database d; connect(d); Rig rig{d}; BotOriginXP::Ledger led; rig.fail_awards = true;
		bool all = true; for (size_t i = 0; i < BotOriginXP::Ledger::kMaxQueued; i++) all = all && led.Queue({1, 50, 0xFF}, rig.hooks());
		CHECK(all && !led.Queue({1, 50, 0xFF}, rig.hooks()) && led.Pending() == BotOriginXP::Ledger::kMaxQueued, "queue is bounded and says so");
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
