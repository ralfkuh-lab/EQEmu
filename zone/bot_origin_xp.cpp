#include "zone/bot_origin_xp.h"

#include "common/database.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/strings.h"

#include <fmt/format.h>
#include <memory>

namespace {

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

Database *BotOriginXP::Connection()
{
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

	if (!tx.Exec(fmt::format(
		"SELECT `level`, `level2`, `race`, `class`, `exp`, `exp_enabled`, `aa_exp`, `aa_points`, `aa_points_spent`, "
		"`e_percent_to_aa`, `points` FROM `character_data` WHERE `id` = {} FOR UPDATE", origin_id
	), r) || !r.RowCount()) {
		tx.Rollback();
		return out;
	}

	Experience::StoredProgression s{};
	{
		auto row = r.begin();
		s.level           = Strings::ToUnsignedInt(row[0]);
		s.level2          = Strings::ToUnsignedInt(row[1]);
		s.base_race       = Strings::ToUnsignedInt(row[2]);
		s.class_id        = Strings::ToUnsignedInt(row[3]);
		s.exp             = Strings::ToUnsignedInt(row[4]);
		s.exp_enabled     = Strings::ToInt(row[5]) != 0;
		s.aa_exp          = Strings::ToUnsignedInt(row[6]);
		s.aa_points       = Strings::ToUnsignedInt(row[7]);
		s.aa_points_spent = Strings::ToUnsignedInt(row[8]);
		s.per_aa          = Strings::ToUnsignedInt(row[9]);
		s.points          = Strings::ToUnsignedInt(row[10]);
	}

	const auto award = compute(s);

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

	auto commit = db.QueryDatabase(std::string("COMMIT"), false);
	if (!commit.Success()) {
		LogError("bot_origin_xp: COMMIT for origin {} sequence {} not confirmed (error {}: {})", origin_id, seq, commit.ErrorNumber(), commit.ErrorMessage());
		out.status = Status::Unclear;
		return out;
	}

	out.status = Status::Ok;
	out.award  = award;

	return out;
}
