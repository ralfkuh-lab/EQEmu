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
#include "zone/experience.h"

#include "common/classes.h"
#include "common/emu_constants.h"
#include "common/eqemu_logsys.h"
#include "common/eqemu_logsys_log_aliases.h"
#include "common/features.h"
#include "common/races.h"
#include "common/rulesys.h"

#include <cmath>

namespace Experience {

uint32 ExpForLevel(uint16 check_level, uint16 base_race, uint8 class_id)
{
	uint16 check_levelm1 = check_level-1;
	float mod;
	if (check_level < 31)
		mod = 1.0;
	else if (check_level < 36)
		mod = 1.1;
	else if (check_level < 41)
		mod = 1.2;
	else if (check_level < 46)
		mod = 1.3;
	else if (check_level < 52)
		mod = 1.4;
	else if (check_level < 53)
		mod = 1.5;
	else if (check_level < 54)
		mod = 1.6;
	else if (check_level < 55)
		mod = 1.7;
	else if (check_level < 56)
		mod = 1.9;
	else if (check_level < 57)
		mod = 2.1;
	else if (check_level < 58)
		mod = 2.3;
	else if (check_level < 59)
		mod = 2.5;
	else if (check_level < 60)
		mod = 2.7;
	else if (check_level < 61)
		mod = 3.0;
	else
		mod = 3.1;

	float base = (check_levelm1)*(check_levelm1)*(check_levelm1);

	mod *= 1000;

	uint32 finalxp = uint32(base * mod);

	if(RuleB(Character,UseOldRaceExpPenalties))
	{
		float racemod = 1.0;
		if(base_race == Race::Troll || base_race == Race::Iksar) {
			racemod = 1.2;
		} else if(base_race == Race::Ogre) {
			racemod = 1.15;
		} else if(base_race == Race::Barbarian) {
			racemod = 1.05;
		} else if(base_race == Race::Halfling) {
			racemod = 0.95;
		}

		finalxp = uint64(finalxp * racemod);
	}

	if(RuleB(Character,UseOldClassExpPenalties))
	{
		float classmod = 1.0;
		if(class_id == Class::Paladin || class_id == Class::ShadowKnight || class_id == Class::Ranger || class_id == Class::Bard) {
			classmod = 1.4;
		} else if(class_id == Class::Monk) {
			classmod = 1.2;
		} else if(class_id == Class::Wizard || class_id == Class::Enchanter || class_id == Class::Magician || class_id == Class::Necromancer) {
			classmod = 1.1;
		} else if(class_id == Class::Rogue) {
			classmod = 0.91;
		} else if(class_id == Class::Warrior) {
			classmod = 0.9;
		}

		finalxp = uint64(finalxp * classmod);
	}

	return finalxp;
}

uint32 RequiredAAExperience()
{
	return RuleI(AA, ExpPerPoint);
}

uint64 ScaleAAXPBasedOnCurrentAATotal(int earned_aa, uint64 add_aaxp)
{
	float baseModifier = RuleR(AA, ModernAAScalingStartPercent);
	int aaMinimum = RuleI(AA, ModernAAScalingAAMinimum);
	int aaLimit = RuleI(AA, ModernAAScalingAALimit);

	// Are we within the scaling window?
	if (earned_aa >= aaLimit || earned_aa < aaMinimum)
	{
		LogDebug("Not within AA scaling window");

		// At or past the limit.  We're done.
		return add_aaxp;
	}

	// We're not at the limit yet.  How close are we?
	int remainingAA = aaLimit - earned_aa;

	// We might not always be X - 0
	int scaleRange = aaLimit - aaMinimum;

	// Normalize and get the effectiveness based on the range and the character's
	// current spent AA.
	float normalizedScale = (float)remainingAA / scaleRange;

	// Scale.
	uint64 totalWithExpMod = add_aaxp * (baseModifier / 100) * normalizedScale;

	// Are we so close to the scale limit that we're earning more XP without scaling?  This
	// will happen when we get very close to the limit.  In this case, just grant the unscaled
	// amount.
	if (totalWithExpMod < add_aaxp)
	{
		return add_aaxp;
	}

	Log(Logs::Detail,
		Logs::None,
		"Total before the modifier %d :: NewTotal %d :: ScaleRange: %d, SpentAA: %d, RemainingAA: %d, normalizedScale: %0.3f",
		add_aaxp, totalWithExpMod, scaleRange, earned_aa, remainingAA, normalizedScale);

	return totalWithExpMod;
}

uint32 MaxBankedGroupLeadershipPoints(int level)
{
	if(level < 35)
		return 4;

	if(level < 51)
		return 6;

	return 8;
}

uint32 MaxBankedRaidLeadershipPoints(int level)
{
	if(level < 45)
		return 6;

	if(level < 55)
		return 8;

	return 10;
}

float ConLevelModifierPercent(uint8 conlevel)
{
	switch (conlevel)
	{
	case ConsiderColor::Green:
		return (float)RuleI(Character, GreenModifier) / 100;
		break;
	case ConsiderColor::LightBlue:
		return (float)RuleI(Character, LightBlueModifier) / 100;
		break;
	case ConsiderColor::DarkBlue:
		return (float)RuleI(Character, BlueModifier) / 100;
		break;
	case ConsiderColor::White:
		return (float)RuleI(Character, WhiteModifier) / 100;
		break;
	case ConsiderColor::Yellow:
		return (float)RuleI(Character, YellowModifier) / 100;
		break;
	case ConsiderColor::Red:
		return (float)RuleI(Character, RedModifier) / 100;
		break;
	default:
		return 0;
	}
}

void CalculateNormalizedAAExp(const Progression &p, uint64 &add_aaxp, uint8 conlevel, bool resexp)
{
	// Functionally this is the same as having the case in the switch, but this is
	// cleaner to read.
	if (ConsiderColor::Gray == conlevel || resexp)
	{
		add_aaxp = 0;
		return;
	}

	// For this, we ignore the provided value of add_aaxp because it doesn't
	// apply.  XP per AA is normalized such that there are X white con kills
	// per AA.

	uint32 whiteConKillsPerAA = RuleI(AA, NormalizedAANumberOfWhiteConPerAA);
	uint32 xpPerAA = RuleI(AA, ExpPerPoint);

	float colorModifier = ConLevelModifierPercent(conlevel);
	float percentToAAXp = (float)p.per_aa / 100;

	// Normalize the amount of AA XP we earned for this kill.
	add_aaxp = percentToAAXp * (xpPerAA / (whiteConKillsPerAA / colorModifier));
}

void CalculateStandardAAExp(const Progression &p, const ZoneContext &z, uint64 &add_aaxp, uint8 conlevel, bool resexp)
{
	if (!resexp)
	{
		//if XP scaling is based on the con of a monster, do that now.
		if (RuleB(Character, UseXPConScaling))
		{
			if (conlevel != 0xFF && !resexp)
			{
				add_aaxp *= ConLevelModifierPercent(conlevel);
			}
		}
	}	//end !resexp

	float aatotalmod = 1.0;
	if (z.zone_exp_multiplier >= 0) {
		aatotalmod *= z.zone_exp_multiplier;
	}

	// Shouldn't race not affect AA XP?
	if (RuleB(Character, UseRaceClassExpBonuses))
	{
		if (p.base_race == Race::Halfling) {
			aatotalmod *= 1.05;
		}

		if (p.class_id == Class::Rogue || p.class_id == Class::Warrior) {
			aatotalmod *= 1.05;
		}
	}

	// why wasn't this here? Where should it be?
	if (z.hotzone)
	{
		aatotalmod += RuleR(Zone, HotZoneBonus);
	}

	if (RuleB(Zone, LevelBasedEXPMods)) {
		if (z.level_exp_mod) {
			add_aaxp *= z.level_aa_exp_mod;
		}
	}

	if (RuleR(Character, FinalExpMultiplier) >= 0) {
		add_aaxp *= RuleR(Character, FinalExpMultiplier);
	}

	if (RuleB(Character, EnableCharacterEXPMods)) {
		add_aaxp *= z.character_aa_exp_mod;
	}

	add_aaxp = (uint64)(RuleR(Character, AAExpMultiplier) * add_aaxp * aatotalmod);
}

bool LeadershipConApplies(uint8 conlevel)
{
	return conlevel == ConsiderColor::DarkBlue || conlevel == ConsiderColor::White || conlevel == ConsiderColor::Yellow || conlevel == ConsiderColor::Red;
}

void CalculateLeadershipExp(const LeadershipInput &l, uint64 &add_exp, uint8 conlevel, LeadershipOutcome &out)
{
	if (l.on && LeadershipConApplies(conlevel))
	{
		add_exp = static_cast<uint64>(static_cast<float>(add_exp) * 0.8f);

		if (l.in_group)
		{
			if (l.group_points < MaxBankedGroupLeadershipPoints(l.level)
				&& RuleI(Character, KillsPerGroupLeadershipAA) > 0)
			{
				uint64 exp = GROUP_EXP_PER_POINT / RuleI(Character, KillsPerGroupLeadershipAA);
				if (l.mentor_percent && l.has_mentoree &&
					l.mentoree_group_points < MaxBankedGroupLeadershipPoints(l.mentoree_level))
				{
					uint64 mentor_exp = exp * (l.mentor_percent / 100.0f);
					exp -= mentor_exp;
					out.mentor_award = true;
					out.mentor_exp = mentor_exp; // ends up rounded down
				}
				if (exp > 0)
				{
					// possible if you mentor 100% to the other client
					out.self_group_award = true;
					out.self_group_exp = exp; // ends up rounded up if mentored, no idea how live actually does it
				}
			}
			else
			{
				out.max_group_msg = true;
			}
		}
		else
		{
			// Raid leaders CAN NOT gain group AA XP, other group leaders can though!
			if (l.raid_leader)
			{
				if (l.raid_points < MaxBankedRaidLeadershipPoints(l.level)
					&& RuleI(Character, KillsPerRaidLeadershipAA) > 0)
				{
					out.self_raid_award = true;
					out.self_raid_exp = RAID_EXP_PER_POINT / RuleI(Character, KillsPerRaidLeadershipAA);
				}
				else
				{
					out.max_raid_msg = true;
				}
			}
			else
			{
				if (l.group_points < MaxBankedGroupLeadershipPoints(l.level)
					&& RuleI(Character, KillsPerGroupLeadershipAA) > 0)
				{
					uint64 exp = GROUP_EXP_PER_POINT / RuleI(Character, KillsPerGroupLeadershipAA);
					if (l.mentor_percent && l.has_mentoree &&
						l.mentoree_group_points < MaxBankedGroupLeadershipPoints(l.mentoree_level))
					{
						uint64 mentor_exp = exp * (l.mentor_percent / 100.0f);
						exp -= mentor_exp;
						out.mentor_award = true;
						out.mentor_exp = mentor_exp;
					}
					if (exp > 0)
					{
						out.self_group_award = true;
						out.self_group_exp = exp;
					}
				}
				else
				{
					out.max_group_msg = true;
				}
			}
		}
	}
}

void CalculateExp(
	const Progression &p, const ZoneContext &z, const LeadershipInput &l, const ExpForLevelFn &exp_for_level,
	const LeadershipFn &on_leadership, const std::function<uint32()> &current_exp,
	uint64 in_add_exp, uint64 &add_exp, uint64 &add_aaxp, uint8 conlevel, bool resexp
)
{
	add_exp = in_add_exp;

	if (!resexp && (p.xp_rate != 0))
	{
		add_exp = static_cast<uint64>(in_add_exp * (static_cast<float>(p.xp_rate) / 100.0f));
	}

	// Make sure it was initialized.
	add_aaxp = 0;

	if (!resexp)
	{
		//figure out how much of this goes to AAs
		add_aaxp = add_exp * p.per_aa / 100;

		//take that amount away from regular exp
		add_exp -= add_aaxp;

		float totalmod = 1.0;
		float zemmod = 1.0;

		//get modifiers
		if (RuleR(Character, ExpMultiplier) >= 0) {
			totalmod *= RuleR(Character, ExpMultiplier);
		}

		//add the zone exp modifier.
		if (z.zone_exp_multiplier >= 0) {
			zemmod *= z.zone_exp_multiplier;
		}

		if (RuleB(Character, UseRaceClassExpBonuses))
		{
			if (p.base_race == Race::Halfling) {
				totalmod *= 1.05;
			}

			if (p.class_id == Class::Rogue || p.class_id == Class::Warrior) {
				totalmod *= 1.05;
			}
		}

		//add hotzone modifier if one has been set.
		if (z.hotzone)
		{
			totalmod += RuleR(Zone, HotZoneBonus);
		}

		add_exp = uint64(float(add_exp) * totalmod * zemmod);

		//if XP scaling is based on the con of a monster, do that now.
		if (RuleB(Character, UseXPConScaling))
		{
			if (conlevel != 0xFF && !resexp)
			{
				add_exp = add_exp * ConLevelModifierPercent(conlevel);
			}
		}

		// Calculate any changes to leadership experience.
		LeadershipOutcome out;
		CalculateLeadershipExp(l, add_exp, conlevel, out);
		on_leadership(out);
	}	//end !resexp

	if (RuleB(Zone, LevelBasedEXPMods)) {
		if (z.level_exp_mod) {
			add_exp *= z.level_exp_mod;
		}
	}

	if (RuleR(Character, FinalExpMultiplier) >= 0) {
		add_exp *= RuleR(Character, FinalExpMultiplier);
	}

	if (RuleB(Character, EnableCharacterEXPMods)) {
		add_exp *= z.character_exp_mod;
	}

	//Enforce Percent XP Cap per kill, if rule is enabled
	int kill_percent_xp_cap = RuleI(Character, ExperiencePercentCapPerKill);
	if (kill_percent_xp_cap >= 0) {
		auto experience_for_level = (exp_for_level(p.level + 1) - exp_for_level(p.level));
		float exp_percent = (float)((float)add_exp / (float)(exp_for_level(p.level + 1) - exp_for_level(p.level))) * (float)100; //EXP needed for level
		if (exp_percent > kill_percent_xp_cap) {
			add_exp = current_exp() + static_cast<uint64>(std::floor(experience_for_level * (kill_percent_xp_cap / 100.0f)));
			return;
		}
	}

	add_exp = current_exp() + add_exp;
}

KillExp CalculateKillAAExp(
	Progression p, const ZoneContext &z, uint64 exp, uint64 aaexp, uint8 conlevel, bool resexp
)
{
	KillExp r;

	// Calculate regular AA XP
	if (!RuleB(AA, NormalizedAAEnabled))
	{
		CalculateStandardAAExp(p, z, aaexp, conlevel, resexp);
	}
	else
	{
		CalculateNormalizedAAExp(p, aaexp, conlevel, resexp);
	}

	// Are we also doing linear AA acceleration?
	if (RuleB(AA, ModernAAScalingEnabled) && aaexp > 0)
	{
		aaexp = ScaleAAXPBasedOnCurrentAATotal(p.aa_points_spent + p.aa_points, aaexp);
	}

	// Check for AA XP Cap
	if (RuleI(AA, MaxAAEXPPerKill) >= 0 && aaexp > RuleI(AA, MaxAAEXPPerKill)) {
		aaexp = RuleI(AA, MaxAAEXPPerKill);
	}

	// Get current AA XP total
	uint32 had_aaexp = p.aa_exp;

	// Add it to the XP we just earned.
	aaexp += had_aaexp;

	// Make sure our new total (existing + just earned) isn't lower than the
	// existing total.  If it is, we overflowed the bounds of uint32 and wrapped.
	// Reset to the existing total.
	if (aaexp < had_aaexp)
	{
		aaexp = had_aaexp;	//watch for wrap
	}

	// Check for Unused AA Cap.  If at or above cap, set AAs to cap, set aaexp to 0 and set aa percentage to 0.
	// Doing this here means potentially one kill wasted worth of experience, but easiest to put it here than to rewrite this function.
	int aa_cap = RuleI(AA, UnusedAAPointCap);

	if (aa_cap >= 0 && aaexp > 0) {
		if (p.aa_points == aa_cap) {
			r.aa_cap_reached = true;
			aaexp = 0;
			p.per_aa = 0;
		} else if (p.aa_points > aa_cap) {
			r.aa_over_cap = true;
			r.aa_cap_value = aa_cap;
			p.aa_points = aa_cap;
			aaexp = 0;
			p.per_aa = 0;
		}
	}

	// AA Sanity Checking for players who set aa exp and deleveled below allowed aa level.
	if (p.level <= 50 && p.per_aa > 0) {
		r.below_aa_level = true;
		aaexp = 0;
		p.per_aa = 0;
	}

	r.exp = exp;
	r.aa_exp = aaexp;
	r.per_aa = p.per_aa;
	r.aa_points = p.aa_points;
	return r;
}

SetExpPlan PlanSetExp(uint8 level, uint64 set_exp, const ExpForLevelFn &exp_for_level, const std::function<void()> &level_step)
{
	SetExpPlan r;

	//check_level represents the level we should be when we have
	//this ammount of exp (once these loops complete)
	uint16 check_level = level+1;
	//see if we gained any levels
	bool level_increase = true;
	int8 level_count = 0;

	while (set_exp >= exp_for_level(check_level)) {
		check_level++;
		if (check_level > 127) {	//hard level cap
			check_level = 127;
			break;
		}
		level_count++;

		level_step();
	}
	//see if we lost any levels
	while (set_exp < exp_for_level(check_level-1)) {
		check_level--;
		if (check_level < 2) {	//hard level minimum
			check_level = 2;
			break;
		}
		level_increase = false;
		level_step();
	}
	check_level--;

	r.check_level = check_level;
	r.level_increase = level_increase;
	r.level_count = level_count;
	r.set_exp = set_exp;
	return r;
}

AAGain PlanAAGain(uint32 aa_points, uint64 set_aaxp, uint32 max_aaxp)
{
	AAGain r;
	r.aa_points = aa_points;
	r.set_aaxp = set_aaxp;

	//see if we gained any AAs
	if (set_aaxp >= max_aaxp) {
		//record how many points we have
		uint32 last_unspentAA = aa_points;

		//figure out how many AA points we get from the exp were setting
		uint32 new_points = set_aaxp / max_aaxp;

		//get remainder exp points
		set_aaxp = set_aaxp - (max_aaxp * new_points);

		//add in how many points we had
		new_points += last_unspentAA;

		r.gained = true;
		r.aa_points = new_points;
		//figure out how many points were actually gained
		r.aa_points_gained = (new_points - last_unspentAA);
		r.set_aaxp = set_aaxp;
	}

	return r;
}

LeadershipXP SetLeadershipExp(uint32 group_points, uint32 raid_points, uint64 group_exp, uint64 raid_exp)
{
	LeadershipXP r{};

	while(group_exp >= GROUP_EXP_PER_POINT) {
		group_exp -= GROUP_EXP_PER_POINT;
		group_points++;
		r.group_points_gained++;
	}
	while(raid_exp >= RAID_EXP_PER_POINT) {
		raid_exp -= RAID_EXP_PER_POINT;
		raid_points++;
		r.raid_points_gained++;
	}

	r.group_points = group_points;
	r.raid_points = raid_points;
	r.group_exp = group_exp;
	r.raid_exp = raid_exp;
	return r;
}

void ApplyMaxLevel(SetExpPlan &plan, uint8 level, uint8 client_max_level, const ExpForLevelFn &exp_for_level)
{
	uint16 check_level = plan.check_level;
	uint64 set_exp = plan.set_exp;

	uint8 max_level = RuleI(Character, MaxExpLevel) + 1;

	if (max_level <= 1) {
		max_level = RuleI(Character, MaxLevel) + 1;
	}

	if (client_max_level) {
		max_level = client_max_level + 1;
	}

	if (check_level > max_level) {
		check_level = max_level;

		if (RuleB(Character, KeepLevelOverMax)) {
			set_exp = exp_for_level(level+1);
		} else {
			set_exp = exp_for_level(max_level);
		}
	}

	plan.check_level = check_level;
	plan.set_exp = set_exp;
	plan.max_level = max_level;
	plan.change_level = (level != check_level) && !(check_level >= max_level);
}

uint64 FinalizeSetExp(uint8 level_now, uint8 max_level, uint64 set_exp, const ExpForLevelFn &exp_for_level)
{
	//If were at max level then stop gaining experience if we make it to the cap
	if (level_now == max_level - 1){
		uint32 expneeded = exp_for_level(max_level);
		if (set_exp > expneeded) {
			set_exp = expneeded;
		}
	}

	return set_exp;
}

LevelTraining ApplyLevelTraining(uint8 level2, uint32 points, uint8 set_level)
{
	if (set_level > level2) {
		if (level2 == 0) {
			points += 5;
		} else {
			points += (5 * (set_level - level2));
		}

		level2 = set_level;
	}

	return {level2, points};
}

bool LeadershipWouldApply(const LeadershipRole &r)
{
	if (!r.leadership_active) {
		return false;
	}

	if (r.group_leader && r.group_count > 2) {
		return true;
	}

	if (!r.in_raid) {
		return false;
	}

	// raid leaders can only gain raid AA XP
	if (r.raid_leader) {
		return r.raid_count > 17;
	}

	if (r.raid_group_id > 11) {   // not in a group
		return false;
	}

	return r.raid_group_leader && r.raid_group_count > 2;
}

KillAward AwardKill(
	const StoredProgression &s, const ZoneContext &z, uint64 in_add_exp, uint8 conlevel, const ExpForLevelFn &exp_for_level
)
{
	KillAward r;
	r.after         = s;
	r.levels_before = s.level;

	if (!s.exp_enabled) {
		return r;
	}

	// Client::AddEXP
	uint32 per_aa = s.per_aa;
	if (per_aa > 100) {
		per_aa = 0;    // stop exploit with sanity check
	}

	auto progression = [&](uint8 level, uint32 aa_exp, uint32 aa_points, uint32 per) {
		return Progression{
			.level           = level,
			.base_race       = s.base_race,
			.class_id        = s.class_id,
			.aa_exp          = aa_exp,
			.aa_points       = aa_points,
			.aa_points_spent = s.aa_points_spent,
			.per_aa          = per,
			.xp_rate         = 100
		};
	};

	uint64 exp   = 0;
	uint64 aaexp = 0;
	CalculateExp(
		progression(s.level, s.aa_exp, s.aa_points, per_aa), z, LeadershipInput{}, exp_for_level, [](const LeadershipOutcome &) {},
		[&s]() { return s.exp; }, in_add_exp, exp, aaexp, conlevel, false
	);

	const auto kill = CalculateKillAAExp(progression(s.level, s.aa_exp, s.aa_points, per_aa), z, exp, aaexp, conlevel, false);
	per_aa = kill.per_aa;

	uint32 aa_points = s.aa_points;
	if (kill.aa_over_cap) {
		aa_points = kill.aa_points;
	}

	// Client::SetEXP
	uint64 set_exp  = kill.exp;
	uint64 set_aaxp = kill.aa_exp;

	const uint32 max_aaxp = RequiredAAExperience();
	if (max_aaxp == 0 || exp_for_level(s.level) == 0xFFFFFFFF) {
		// invalid class/race: Client::SetEXP sets nothing, but AddEXP already stored the AA percent and unused-AA cap
		r.changed         = true;
		r.after.per_aa    = per_aa;
		r.after.aa_points = aa_points;
		return r;
	}

	auto plan = PlanSetExp(s.level, set_exp, exp_for_level, []() {});
	const auto aa = PlanAAGain(aa_points, set_aaxp, max_aaxp);
	set_aaxp = aa.set_aaxp;
	if (aa.gained) {
		aa_points = aa.aa_points;
		r.aa_points_gained = aa.aa_points_gained;
	}

	ApplyMaxLevel(plan, s.level, 0, exp_for_level);
	set_exp = plan.set_exp;

	uint8  level  = s.level;
	uint8  level2 = s.level2;
	uint32 points = s.points;
	if (plan.change_level && exp_for_level(plan.check_level) != 0xFFFFFFFF) {   // Client::SetLevel's guard
		const auto training = ApplyLevelTraining(level2, points, plan.check_level);
		level2 = training.level2;
		points = training.points;
		level  = plan.check_level;
		r.level_changed = true;
	}

	set_exp = FinalizeSetExp(level, plan.max_level, set_exp, exp_for_level);

	if (level < 51) {
		per_aa = 0;   // turn off aa exp if they drop below 51
	}

	r.changed             = true;
	r.after.level         = level;
	r.after.level2        = level2;
	r.after.points        = points;
	r.after.exp           = static_cast<uint32>(set_exp);
	r.after.aa_exp        = static_cast<uint32>(set_aaxp);
	r.after.aa_points     = aa_points;
	r.after.per_aa        = per_aa;
	return r;
}

} // namespace Experience
