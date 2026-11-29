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
#include "zone/bot_command.h"

#include <cctype>
#include <cstdlib>
#include <optional>

// op-spelltype (owner 2026-11-29): a spell setting belongs to one spell in one type group. The commands take the type as an optional
// last argument; only a MISSING one means every type the spell has in the class list (add) or every setting row of the spell (the rest).
// A given type must be a whole number naming a bot spell type (or 65535, the neutral rows); add takes only a type of the spell's list
// rows. nullopt = refused, the client was told why.
static std::optional<std::vector<uint16>> spell_setting_types(Client* c, Bot* b, const Seperator* sep, int arg, uint16 spell_id, bool add)
{
	auto list = b->GetBotSpellListTypes(spell_id);
	if (list.empty()) {
		list.push_back(BOT_SPELL_SETTING_NO_TYPE);
	}

	const std::string given = sep->arg[arg];
	if (given.empty()) {
		return add ? list : b->GetBotSpellSettingTypes(spell_id);
	}

	char* end = nullptr;
	const auto v = std::strtoul(given.c_str(), &end, 10);
	const auto t = static_cast<uint16>(v);
	const bool number = std::isdigit(static_cast<unsigned char>(given[0])) && *end == '\0' && v <= BOT_SPELL_SETTING_NO_TYPE;
	if (!number || (t != BOT_SPELL_SETTING_NO_TYPE && !Bot::IsValidBotSpellType(t))) {
		c->Message(Chat::White, fmt::format("Spell type '{}' is not a bot spell type (a number, or 65535 for a row of no group).", given).c_str());
		return std::nullopt;
	}

	if (add && std::find(list.begin(), list.end(), t) == list.end()) {
		c->Message(Chat::White, fmt::format("{} ({}) is not in the {} group of {}'s spell list.", spells[spell_id].name, spell_id, Bot::GetSpellTypeNameByID(t), b->GetCleanName()).c_str());
		return std::nullopt;
	}

	return std::vector<uint16>{ t };
}

static std::string spell_setting_type_names(const std::vector<uint16>& types)
{
	std::vector<std::string> names;
	for (const auto t : types) {
		names.push_back(t == BOT_SPELL_SETTING_NO_TYPE ? "none" : fmt::format("{} ({})", Bot::GetSpellTypeNameByID(t), t));
	}

	return Strings::Implode(", ", names);
}

void bot_command_spell_list(Client* c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_list", sep->arg[0], "spells")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Min Level] (Level is optional)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	uint8 min_level = 0;

	if (sep->IsNumber(1)) {
		min_level = static_cast<uint8>(Strings::ToUnsignedInt(sep->arg[1]));
	}

	my_bot->ListBotSpells(min_level);
}

void bot_command_spell_settings_add(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_settings_add", sep->arg[0], "spellsettingsadd")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Priority] [Min HP] [Max HP] [Spell Type] (type optional: without it every type of the spell in the class list)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	auto arguments = sep->argnum;
	if (
		arguments < 4 ||
		!sep->IsNumber(1) ||
		!sep->IsNumber(2) ||
		!sep->IsNumber(3) ||
		!sep->IsNumber(4)
		) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Priority] [Min HP] [Max HP]",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));

	if (!IsValidSpell(spell_id)) {
		c->Message(
			Chat::White,
			fmt::format(
				"Spell ID {} is invalid or could not be found.",
				spell_id
			).c_str()
		);
		return;
	}

	const auto given = spell_setting_types(c, my_bot, sep, 5, spell_id, true);
	if (!given) {
		return;
	}

	std::vector<uint16> types;
	for (const auto t : *given) {
		if (!my_bot->GetBotSpellSetting(spell_id, t)) {
			types.push_back(t);
		}
	}

	if (types.empty()) {
		c->Message(
			Chat::White,
			fmt::format(
				"{} already has a spell setting for {} ({}), trying using {} instead.",
				my_bot->GetCleanName(),
				spells[spell_id].name,
				spell_id,
				Saylink::Silent("^spellsettingsupdate")
			).c_str()
		);
		return;
	}

	auto priority = static_cast<int16>(Strings::ToInt(sep->arg[2]));
	auto min_hp = static_cast<int8>(EQ::Clamp(Strings::ToInt(sep->arg[3]), -1, 99));
	auto max_hp = static_cast<int8>(EQ::Clamp(Strings::ToInt(sep->arg[4]), -1, 100));

	BotSpellSetting bs;

	bs.priority = priority;
	bs.min_hp = min_hp;
	bs.max_hp = max_hp;

	for (const auto t : types) {
		if (!my_bot->AddBotSpellSetting(spell_id, t, &bs)) {
			c->Message(
				Chat::White,
				fmt::format(
					"Failed to add spell setting for {}.",
					my_bot->GetCleanName()
				).c_str()
			);
			return;
		}
	}

	my_bot->AI_AddBotSpells(my_bot->GetBotSpellID());

	c->Message(
		Chat::White,
		fmt::format(
			"Successfully added spell setting for {}.",
			my_bot->GetCleanName()
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell Setting Added | Spell: {} ({}) | Type: {}",
			spells[spell_id].name,
			spell_id,
			spell_setting_type_names(types)
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell Setting Added | Priority: {} Health: {}",
			priority,
			my_bot->GetHPString(min_hp, max_hp)
		).c_str()
	);
}

void bot_command_spell_settings_delete(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_settings_delete", sep->arg[0], "spellsettingsdelete")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Spell Type] (type optional: without it every setting row of the spell)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	auto arguments = sep->argnum;
	if (
		arguments < 1 ||
		!sep->IsNumber(1)
		) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Spell Type] (type optional: without it every setting row of the spell)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));

	if (!IsValidSpell(spell_id)) {
		c->Message(
			Chat::White,
			fmt::format(
				"Spell ID {} is invalid or could not be found.",
				spell_id
			).c_str()
		);
		return;
	}

	const auto picked = spell_setting_types(c, my_bot, sep, 2, spell_id, false);
	if (!picked) {
		return;
	}

	const auto& types = *picked;
	bool deleted = !types.empty();
	for (const auto t : types) {
		deleted = my_bot->DeleteBotSpellSetting(spell_id, t) && deleted;
	}

	if (!deleted) {
		c->Message(
			Chat::White,
			fmt::format(
				"Failed to delete spell setting for {}.",
				my_bot->GetCleanName()
			).c_str()
		);
		return;
	}

	my_bot->AI_AddBotSpells(my_bot->GetBotSpellID());

	c->Message(
		Chat::White,
		fmt::format(
			"Successfully deleted spell setting for {}.",
			my_bot->GetCleanName()
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell Setting Deleted | Spell: {} ({}) | Type: {}",
			spells[spell_id].name,
			spell_id,
			spell_setting_type_names(types)
		).c_str()
	);
}

void bot_command_spell_settings_list(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_settings_list", sep->arg[0], "spellsettings")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {}",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	my_bot->ListBotSpellSettings();
}

void bot_command_spell_settings_toggle(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_settings_toggle", sep->arg[0], "spellsettingstoggle")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Toggle] [Spell Type] (type optional: without it every setting row of the spell)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	auto arguments = sep->argnum;
	if (
		arguments < 2 ||
		!sep->IsNumber(1)
		) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Toggle] [Spell Type] (type optional: without it every setting row of the spell)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));
	if (!IsValidSpell(spell_id)) {
		c->Message(
			Chat::White,
			fmt::format(
				"Spell ID {} is invalid or could not be found.",
				spell_id
			).c_str()
		);
		return;
	}

	bool toggle = (
		sep->IsNumber(2) ?
			Strings::ToInt(sep->arg[2]) != 0 :
			atobool(sep->arg[2])
	);

	const auto picked = spell_setting_types(c, my_bot, sep, 3, spell_id, false);
	if (!picked) {
		return;
	}

	const auto& types = *picked;
	if (types.empty()) {
		return;
	}

	for (const auto t : types) {
		auto obs = my_bot->GetBotSpellSetting(spell_id, t);
		if (!obs) {
			return;
		}

		BotSpellSetting bs;

		bs.priority = obs->priority;
		bs.min_hp = obs->min_hp;
		bs.max_hp = obs->max_hp;
		bs.is_enabled = toggle;

		if (!my_bot->UpdateBotSpellSetting(spell_id, t, &bs)) {
			c->Message(
				Chat::White,
				fmt::format(
					"Failed to {}able spell for {}.",
					toggle ? "en" : "dis",
					my_bot->GetCleanName()
				).c_str()
			);
			return;
		}
	}

	my_bot->AI_AddBotSpells(my_bot->GetBotSpellID());

	c->Message(
		Chat::White,
		fmt::format(
			"Successfully {}abled spell for {}.",
			toggle ? "en" : "dis",
			my_bot->GetCleanName()
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell {}abled | Spell: {} ({}) | Type: {}",
			toggle ? "En" : "Dis",
			spells[spell_id].name,
			spell_id,
			spell_setting_type_names(types)
		).c_str()
	);
}

void bot_command_spell_settings_update(Client *c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_spell_settings_update", sep->arg[0], "spellsettingsupdate")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Priority] [Min HP] [Max HP] [Spell Type] or {} [Spell ID] byname [Bot Name] [Spell Type] (the bot reads its saved spell settings again; type optional: without it every setting row of the spell)",
				sep->arg[0],
				sep->arg[0]
			).c_str()
		);
		return;
	}

	// opus-badgedlg (owner 2026-11-23: a spell switch of the panel takes effect at once): `^spellsettingsupdate <spell id> byname <bot>`
	// puts the bot's SAVED per-spell settings (bot_spell_settings - the panel wrote the row, priority / min HP / max HP / enabled) on the
	// spawned bot: it reads its rows again and rebuilds its spell list. No SQL write here; a row the panel removed is gone from the bot too.
	if (sep->IsNumber(1) && !strcasecmp(sep->arg[2], "byname")) {
		auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));
		if (!IsValidSpell(spell_id)) {
			c->Message(Chat::White, fmt::format("Spell ID {} is invalid or could not be found.", spell_id).c_str());
			return;
		}

		std::vector<Bot*> sbl;
		if (ActionableBots::PopulateSBL(c, sep->arg[2], sbl, ActionableBots::ABM_ByName, sep->arg[3]) == ActionableBots::ABT_None) {
			return;
		}

		sbl.erase(std::remove(sbl.begin(), sbl.end(), nullptr), sbl.end());
		// a GIVEN type is checked before anything is reloaded (it does not depend on the bot); a missing one reads the rows after the reload
		if (sep->arg[4][0] && !sbl.empty() && !spell_setting_types(c, sbl.front(), sep, 4, spell_id, false)) {
			return;
		}

		for (auto my_bot : sbl) {
			my_bot->LoadBotSpellSettings();
			my_bot->AI_AddBotSpells(my_bot->GetBotSpellID());
			const auto picked = spell_setting_types(c, my_bot, sep, 4, spell_id, false);
			if (!picked) {
				return;
			}

			std::vector<std::string> rows;
			for (const auto t : *picked) {
				const auto* bs = my_bot->GetBotSpellSetting(spell_id, t);
				rows.push_back(
					fmt::format(
						"{}: {}",
						spell_setting_type_names({t}),
						bs ? fmt::format("{}, priority {}, health {}", bs->is_enabled ? "enabled" : "disabled", bs->priority, my_bot->GetHPString(bs->min_hp, bs->max_hp)) : "the class list applies"
					)
				);
			}

			c->Message(
				Chat::Green,
				fmt::format(
					"{} says, 'My spell settings for {} ({}) were reloaded: {}.'",
					my_bot->GetCleanName(),
					spells[spell_id].name,
					spell_id,
					rows.empty() ? std::string("the class list applies") : Strings::Implode("; ", rows)
				).c_str()
			);
		}
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	auto arguments = sep->argnum;
	if (
		arguments < 4 ||
		!sep->IsNumber(1) ||
		!sep->IsNumber(2) ||
		!sep->IsNumber(3) ||
		!sep->IsNumber(4)
		) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID] [Priority] [Min HP] [Max HP] [Spell Type] (type optional: without it every setting row of the spell)",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));

	if (!IsValidSpell(spell_id)) {
		c->Message(
			Chat::White,
			fmt::format(
				"Spell ID {} is invalid or could not be found.",
				spell_id
			).c_str()
		);
		return;
	}

	auto priority = static_cast<int16>(Strings::ToInt(sep->arg[2]));
	auto min_hp = static_cast<int8>(EQ::Clamp(Strings::ToInt(sep->arg[3]), -1, 99));
	auto max_hp = static_cast<int8>(EQ::Clamp(Strings::ToInt(sep->arg[4]), -1, 100));

	BotSpellSetting bs;

	bs.priority = priority;
	bs.min_hp = min_hp;
	bs.max_hp = max_hp;

	const auto picked = spell_setting_types(c, my_bot, sep, 5, spell_id, false);
	if (!picked) {
		return;
	}

	const auto& types = *picked;
	bool updated = !types.empty();
	for (const auto t : types) {
		updated = my_bot->UpdateBotSpellSetting(spell_id, t, &bs) && updated;
	}

	if (!updated) {
		c->Message(
			Chat::White,
			fmt::format(
				"Failed to update spell setting for {}.",
				my_bot->GetCleanName()
			).c_str()
		);
		return;
	}

	my_bot->AI_AddBotSpells(my_bot->GetBotSpellID());

	c->Message(
		Chat::White,
		fmt::format(
			"Successfully updated spell setting for {}.",
			my_bot->GetCleanName()
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell Setting Updated | Spell: {} ({}) | Type: {}",
			spells[spell_id].name,
			spell_id,
			spell_setting_type_names(types)
		).c_str()
	);

	c->Message(
		Chat::White,
		fmt::format(
			"Spell Setting Updated | Priority: {} Health: {}",
			priority,
			my_bot->GetHPString(min_hp, max_hp)
		).c_str()
	);
}

void bot_spell_info_dialogue_window(Client* c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_spell_info_dialogue_window", sep->arg[0], "spellinfo")) {
		return;
	}

	auto arguments = sep->argnum;
	if (
		arguments < 1 ||
		!sep->IsNumber(1)
		) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [Spell ID]",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	auto spell_id = static_cast<uint16>(Strings::ToUnsignedInt(sep->arg[1]));
	auto min_level = spells[spell_id].classes;
	auto class_level = min_level[my_bot->GetBotClass() - 1];

	if (class_level > my_bot->GetLevel()) {
		c->Message(Chat::White, "This is not a usable spell by your bot.");
		return;
	}

	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT value FROM db_str WHERE id = {} and type = 6 LIMIT 1",
			spells[spell_id].description_id
		)
	);

	if (!results.Success() || !results.RowCount()) {
		c->Message(Chat::White, "No Spell Information Available for this.");
		return;
	}

	auto row = results.begin();
	std::string spell_desc = row[0];

	auto m = DialogueWindow::TableRow(
		DialogueWindow::TableCell("Spell Effect: ") +
		DialogueWindow::TableCell(spell_desc)
	);

	m += DialogueWindow::TableRow(
		DialogueWindow::TableCell("Spell Level: ") +
		DialogueWindow::TableCell(fmt::format("{}", class_level))
	);

	c->SendPopupToClient(
		fmt::format(
			"Spell: {}", spells[spell_id].name
		).c_str(),
		DialogueWindow::Table(m).c_str()
	);
}

void bot_command_enforce_spell_list(Client* c, const Seperator *sep)
{
	if (helper_command_alias_fail(c, "bot_command_enforce_spell_list", sep->arg[0], "enforcespellsettings")) {
		return;
	}

	if (helper_is_help_or_usage(sep->arg[1])) {
		c->Message(
			Chat::White,
			fmt::format(
				"Usage: {} [True|False] (Blank to toggle]",
				sep->arg[0]
			).c_str()
		);
		return;
	}

	auto my_bot = ActionableBots::AsTarget_ByBot(c);
	if (!my_bot) {
		c->Message(Chat::White, "You must target a bot that you own to use this command.");
		return;
	}

	bool enforce_state = (sep->argnum > 0) ? Strings::ToBool(sep->arg[1]) : !my_bot->GetBotEnforceSpellSetting();
	my_bot->SetBotEnforceSpellSetting(enforce_state);

	c->Message(
		Chat::White,
		fmt::format(
			"{}'s Spell Settings List entries are now {}.",
			my_bot->GetCleanName(),
			my_bot->GetBotEnforceSpellSetting() ? "enforced" : "optional"
		).c_str()
	);
}
