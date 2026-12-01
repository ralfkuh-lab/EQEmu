/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/strings.h"
#include "zone/bot_command.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/groups.h"
#include "zone/raids.h"

#include <unordered_set>
#include <vector>

void bot_command_raid_group(Client *c, const Seperator *sep)
{
	if (!c) {
		return;
	}
	if (helper_command_alias_fail(c, "bot_command_raid_group", sep->arg[0], "raidgroup")) {
		return;
	}
	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(Chat::White, "usage: %s <bot1> [<bot2> ... <bot%u>]", sep->arg[0], MAX_GROUP_MEMBERS);
		return;
	}

	std::vector<std::string> names;
	std::unordered_set<std::string> seen;
	for (uint16 i = 1; i <= sep->argnum; ++i) {
		if (!sep->arg[i] || sep->arg[i][0] == '\0') {
			continue;
		}
		if (names.size() >= MAX_GROUP_MEMBERS) {
			c->Message(Chat::Red, "You can add at most %u bots to a single raid group.", MAX_GROUP_MEMBERS);
			return;
		}
		std::string key = Strings::ToLower(sep->arg[i]);
		if (!seen.insert(key).second) {
			c->Message(Chat::Red, "Duplicate bot name '%s' in raidgroup list.", sep->arg[i]);
			return;
		}
		names.emplace_back(sep->arg[i]);
	}

	if (names.empty()) {
		c->Message(Chat::White, "usage: %s <bot1> [<bot2> ... <bot%u>]", sep->arg[0], MAX_GROUP_MEMBERS);
		return;
	}

	std::vector<Bot*> bots;
	bots.reserve(names.size());
	for (const auto& name : names) {
		Bot* b = entity_list.GetBotByBotName(name);
		if (!b) {
			c->Message(Chat::Red, "%s is not currently spawned in this zone.", name.c_str());
			return;
		}
		if (b->GetControllerCharacterID() != c->CharacterID() || b->GetBotOwner() != c) {
			c->Message(Chat::Red, "You do not control %s.", b->GetCleanName());
			return;
		}
		if (b->GetGroup()) {
			c->Message(Chat::Red, "%s is already in a group.", b->GetCleanName());
			return;
		}
		if (b->IsRaidGrouped() || entity_list.GetRaidByBotName(b->GetName())) {
			c->Message(Chat::Red, "%s is already in a raid.", b->GetCleanName());
			return;
		}
		bots.push_back(b);
	}

	Raid* raid = entity_list.GetRaidByClient(c);
	Group* g_invitor = c->GetGroup();

	if (raid) {
		if (static_cast<size_t>(raid->RaidCount()) + bots.size() > MAX_RAID_MEMBERS) {
			c->Message(Chat::Red, "Not enough space in the raid (%u/%u members).", raid->RaidCount(), MAX_RAID_MEMBERS);
			return;
		}
		const uint32 caller_gid = raid->GetGroup(c);
		const bool caller_groupless = (caller_gid == RAID_GROUPLESS || caller_gid >= MAX_RAID_GROUPS);
		uint32 free_groups = 0;
		for (uint32 gid = 0; gid < MAX_RAID_GROUPS; ++gid) {
			if (raid->GroupCount(gid) == 0) {
				++free_groups;
			}
		}
		if (free_groups < (caller_groupless ? 2U : 1U)) {
			if (caller_groupless) {
				c->Message(Chat::Red, "Not enough free raid subgroups available (need one for you and one for the bots).");
			} else {
				c->Message(Chat::Red, "No free raid subgroup is available (all %u raid groups are occupied).", MAX_RAID_GROUPS);
			}
			return;
		}
		if (caller_groupless) {
			const uint32 caller_new_gid = raid->GetFreeGroup();
			if (caller_new_gid == RAID_GROUPLESS || caller_new_gid >= MAX_RAID_GROUPS) {
				c->Message(Chat::Red, "No free raid subgroup available for you.");
				return;
			}
			raid->MoveMember(c->GetName(), caller_new_gid);
			raid->SetGroupLeader(c->GetName(), true);
			raid->GroupUpdate(caller_new_gid);
		}
	} else {
		const size_t caller_count = g_invitor ? g_invitor->GroupCount() : 1;
		if (caller_count + bots.size() > MAX_RAID_MEMBERS) {
			c->Message(Chat::Red, "Not enough space in the raid (max %u members).", MAX_RAID_MEMBERS);
			return;
		}
		raid = new Raid(c);
		entity_list.AddRaid(raid);
		raid->SetRaidDetails();

		if (g_invitor) {
			Bot::ProcessBotGroupAdd(g_invitor, raid, nullptr, true, true);
		} else {
			raid->SendRaidCreate(c);
			raid->AddMember(c, 0, true, true, true);
			raid->SendMakeLeaderPacketTo(c->GetName(), c);
			raid->SendBulkRaid(c);
			if (raid->IsLocked()) {
				raid->SendRaidLockTo(c);
			}
		}
	}

	const uint32 free_gid = raid->GetFreeGroup();
	if (free_gid == RAID_GROUPLESS || free_gid >= MAX_RAID_GROUPS) {
		c->Message(Chat::Red, "No free raid subgroup is available (all %u raid groups are occupied).", MAX_RAID_GROUPS);
		return;
	}

	for (size_t i = 0; i < bots.size(); ++i) {
		raid->AddBot(bots[i], free_gid, false, i == 0, false);
	}
	raid->GroupUpdate(free_gid);
	c->Message(Chat::White, "Added %zu bot(s) to raid group %u.", bots.size(), free_gid + 1);
}

// op-logoutall: the RoF2 client ignores the name of `/raiddisband <name>` (it takes the caller, or its raid window's selection, out)
void bot_command_raid_remove(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_raid_remove", sep->arg[0], "raidremove")) {
		return;
	}
	if (helper_is_help_or_usage(sep->arg[1]) || !sep->arg[1][0]) {
		c->Message(Chat::White, "usage: %s <name> [<name> ...]", sep->arg[0]);
		return;
	}

	Raid* raid = entity_list.GetRaidByClient(c);
	for (uint16 i = 1; i <= sep->argnum; ++i) {
		const std::string name = sep->arg[i];
		if (!raid || !raid->IsRaidMember(name.c_str()) || Strings::EqualFold(name, c->GetName())) {
			c->Message(Chat::Red, "%s is not another member of your raid.", name.c_str());
			continue;
		}
		// (an absent leader must not lock the raid, a player in the world, in whichever zone, leaves by himself: ^raidleave)
		auto in_world = database.QueryDatabase(
			fmt::format(
				"SELECT COALESCE(s.`mode` = 'client', c.`ingame`) FROM `character_data` c "
				"LEFT JOIN `bot_origin_state` s ON s.`character_id` = c.`id` WHERE c.`name` = '{}'",
				Strings::Escape(name)
			)
		);
		if (!in_world.Success() || (in_world.RowCount() && Strings::ToBool(in_world.begin()[0]))) {
			c->Message(Chat::Red, "%s is in the world.", name.c_str());
			continue;
		}
		Raid::TakeOut(name);
		c->Message(Chat::White, "%s is out of your raid.", name.c_str());
	}
}

// op-logoutall: `/raiddisband` of the RoF2 client takes what is selected in its raid window out; this names nobody but the caller
void bot_command_raid_leave(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_raid_leave", sep->arg[0], "raidleave")) {
		return;
	}

	Raid* raid = entity_list.GetRaidByClient(c);
	if (!raid) {
		c->Message(Chat::Red, "You are in no raid.");
		return;
	}
	raid->VerifyRaid();
	raid->Leave(c);
}
