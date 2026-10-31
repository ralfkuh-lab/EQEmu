#include "common/bot_origin_state.h"

#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/rulesys.h"

#include <fmt/format.h>
#include <random>

namespace {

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

BotOriginState::Status BotOriginState::AcquireClient(Database& db, uint32_t character_id, bool zoning, uint64_t& session)
{
	session = 0;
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

	session = NewSession();
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'client', `controller_id` = {0}, `session_id` = {1}, `holder_id` = 0, `handoff_ready` = 1 "
		"WHERE `character_id` = {0} AND `mode` IN ('idle', 'client')",
		character_id, session
	), &affected)) {
		return Status::Unavailable;
	}

	if (affected != 1) {
		session = 0;
		return Status::Refused;
	}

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

BotOriginState::Status BotOriginState::AcquireBot(Database& db, uint32_t origin_id, uint32_t controller_id, uint64_t& session)
{
	session = 0;
	uint32_t affected = 0;

	if (!EnsureRow(db, origin_id)) {
		return Status::Unavailable;
	}

	const uint64_t fresh = NewSession();
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'bot', `controller_id` = {}, `session_id` = {}, `holder_id` = {}, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'idle'",
		controller_id, fresh, HolderId(), origin_id
	), &affected)) {
		return Status::Unavailable;
	}

	if (affected == 1) {
		session = fresh;
		return Status::Ok;
	}

	// not idle: the only other way in is a zoning handoff of the same controller; the takeover gets a fresh session
	if (!Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `holder_id` = {}, `session_id` = {}, `handoff_ready` = 0 "
		"WHERE `character_id` = {} AND `mode` = 'bot' AND `controller_id` = {} AND `handoff_ready` = 1",
		HolderId(), fresh, origin_id, controller_id
	), &affected)) {
		return Status::Unavailable;
	}

	if (affected != 1) {
		return Status::Refused;
	}

	session = fresh;

	return Status::Ok;
}

bool BotOriginState::ReleaseBot(Database& db, uint32_t origin_id, uint64_t session, bool handoff)
{
	if (!session) {
		return false;
	}

	uint32_t affected = 0;
	const std::string set = handoff ?
		"`holder_id` = 0, `handoff_ready` = 1" :
		"`mode` = 'idle', `controller_id` = 0, `session_id` = 0, `holder_id` = 0, `handoff_ready` = 0";

	return Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET {} WHERE `character_id` = {} AND `mode` = 'bot' AND `session_id` = {} AND `holder_id` = {}",
		set, origin_id, session, HolderId()
	), &affected) && affected == 1;
}

void BotOriginState::CancelHandoffs(Database& db, uint32_t controller_id)
{
	Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `mode` = 'idle', `controller_id` = 0, `session_id` = 0, `holder_id` = 0, `handoff_ready` = 0 "
		"WHERE `mode` = 'bot' AND `controller_id` = {} AND `handoff_ready` = 1 AND `holder_id` = 0",
		controller_id
	));
}

bool BotOriginState::BookDeath(Database& db, uint32_t origin_id, uint32_t lockout_seconds)
{
	return EnsureRow(db, origin_id) && Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `dead_until` = UNIX_TIMESTAMP() + {}, `recovery_pending` = 1 WHERE `character_id` = {}",
		lockout_seconds, origin_id
	));
}

uint32_t BotOriginState::DeadRemaining(Database& db, uint32_t origin_id)
{
	auto results = db.QueryDatabase(fmt::format(
		"SELECT IF(`dead_until` > UNIX_TIMESTAMP(), `dead_until` - UNIX_TIMESTAMP(), 0) FROM `bot_origin_state` WHERE `character_id` = {}",
		origin_id
	));
	if (!results.Success() || !results.RowCount()) {
		return 0;
	}

	return std::stoul(results.begin()[0]);
}

bool BotOriginState::RecoveryPending(Database& db, uint32_t origin_id)
{
	auto results = db.QueryDatabase(fmt::format(
		"SELECT `recovery_pending` FROM `bot_origin_state` WHERE `character_id` = {}", origin_id
	));

	return results.Success() && results.RowCount() && std::stoul(results.begin()[0]) != 0;
}

bool BotOriginState::ClearRecovery(Database& db, uint32_t origin_id)
{
	return Run(db, fmt::format(
		"UPDATE `bot_origin_state` SET `recovery_pending` = 0 WHERE `character_id` = {}", origin_id
	));
}
