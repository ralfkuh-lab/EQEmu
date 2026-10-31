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
#pragma once

#include "common/types.h"

#include <functional>

// Value-based experience core. It only knows numbers: progression state in, new values out.
// Everything with a side effect (packets, messages, quest events, Lua overrides, guild/merc,
// evolving items, saving) stays in the callers (Client::AddEXP/SetEXP/SetLevel), which build the
// inputs from the Client/zone and apply the outputs. The formulas were moved out of zone/exp.cpp
// unchanged, including their float/integer conversions and order.
namespace Experience {

	// Client::GetEXPForLevel, i.e. including the Lua override.
	using ExpForLevelFn = std::function<uint32(uint16)>;

	// The recipient's progression state and identity (race/class only matter for bonuses).
	struct Progression {
		uint8  level;
		uint16 base_race;
		uint8  class_id;
		uint32 aa_exp;
		uint32 aa_points;        // unspent
		uint32 aa_points_spent;
		uint32 per_aa;           // % of the kill going to AA (m_epp.perAA)
		int    xp_rate;          // Client::XPRate, runtime state, default 100
	};

	// Context of the zone where the kill happens (not where the recipient is stored).
	struct ZoneContext {
		float zone_exp_multiplier;    // zone->newzone_data.zone_exp_multiplier
		bool  hotzone;
		float level_exp_mod;          // zone->level_exp_mod[level].ExpMod (0 = none)
		float level_aa_exp_mod;       // zone->level_exp_mod[level].AAExpMod
		float character_exp_mod;      // zone->GetEXPModifier(c), only read with Character:EnableCharacterEXPMods
		float character_aa_exp_mod;   // zone->GetAAEXPModifier(c), same
	};

	// Leadership state of the recipient, only needed when leadership XP is on and the con qualifies.
	struct LeadershipInput {
		bool   on;                // Client::IsLeadershipEXPOn()
		bool   in_group;          // GetGroup() != nullptr (else raid)
		bool   raid_leader;       // raid->IsLeader(this), only used when !in_group
		uint8  level;
		uint32 group_points;
		uint32 raid_points;
		int    mentor_percent;    // of the group (or raid group) of the recipient
		bool   has_mentoree;
		uint8  mentoree_level;
		uint32 mentoree_group_points;
	};

	// What the caller has to do for leadership, in this order. Handed to the on_leadership callback at
	// the point inside CalculateExp where the effects always happened, so messages and Lua calls keep their order.
	struct LeadershipOutcome {
		bool   mentor_award    = false;   // mentoree->AddLeadershipEXP(mentor_exp, 0) + GAIN_GROUP_LEADERSHIP_EXP to mentoree
		uint64 mentor_exp      = 0;
		bool   self_group_award = false;  // AddLeadershipEXP(self_group_exp, 0) + GAIN_GROUP_LEADERSHIP_EXP
		uint64 self_group_exp  = 0;
		bool   self_raid_award = false;   // AddLeadershipEXP(0, self_raid_exp) + GAIN_RAID_LEADERSHIP_EXP
		uint64 self_raid_exp   = 0;
		bool   max_group_msg   = false;   // MAX_GROUP_LEADERSHIP_POINTS
		bool   max_raid_msg    = false;   // MAX_RAID_LEADERSHIP_POINTS
	};

	using LeadershipFn = std::function<void(const LeadershipOutcome &)>;

	// Result of CalculateKillAAExp: the AA side of a kill, computed from the state as it is after the hooks.
	struct KillExp {
		uint64            exp = 0;               // new total XP to set
		uint64            aa_exp = 0;            // new total AA XP to set
		uint32            per_aa = 0;            // new AA percent (to store back)
		uint32            aa_points = 0;         // unspent AA points after the unused-AA cap
		bool              aa_cap_reached = false;   // AA_CAP message
		bool              aa_over_cap = false;      // OVER_AA_CAP message with aa_cap_value, aa_points was lowered
		int               aa_cap_value = 0;
		bool              below_aa_level = false;   // "below the level allowed to gain AA Experience"
	};

	// Client::SetLeadershipEXP: whole points out of the leadership XP, rest kept (group/raid separately).
	struct LeadershipXP {
		uint32 group_points, raid_points;
		uint64 group_exp, raid_exp;      // rest below one point
		uint64 group_points_gained, raid_points_gained;
	};
	LeadershipXP SetLeadershipExp(uint32 group_points, uint32 raid_points, uint64 group_exp, uint64 raid_exp);

	uint32 ExpForLevel(uint16 check_level, uint16 base_race, uint8 class_id);
	uint32 RequiredAAExperience();
	float  ConLevelModifierPercent(uint8 conlevel);
	uint32 MaxBankedGroupLeadershipPoints(int level);
	uint32 MaxBankedRaidLeadershipPoints(int level);

	uint64 ScaleAAXPBasedOnCurrentAATotal(int earned_aa, uint64 add_aaxp);
	void   CalculateNormalizedAAExp(const Progression &p, uint64 &add_aaxp, uint8 conlevel, bool resexp);
	void   CalculateStandardAAExp(const Progression &p, const ZoneContext &z, uint64 &add_aaxp, uint8 conlevel, bool resexp);
	void   CalculateLeadershipExp(const LeadershipInput &l, uint64 &add_exp, uint8 conlevel, LeadershipOutcome &out);
	bool   LeadershipConApplies(uint8 conlevel);
	void   CalculateExp(
		const Progression &p, const ZoneContext &z, const LeadershipInput &l, const ExpForLevelFn &exp_for_level,
		const LeadershipFn &on_leadership, const std::function<uint32()> &current_exp,
		uint64 in_add_exp, uint64 &add_exp, uint64 &add_aaxp, uint8 conlevel, bool resexp
	);

	// Client::AddEXP after CalculateExp: standard/normalized AA XP, scaling, caps, bank cap. `p` must be
	// read after CalculateExp returned (its Lua hooks may change the AA percent, points and AA XP);
	// exp is CalculateExp's add_exp, aaxp its add_aaxp.
	KillExp CalculateKillAAExp(
		Progression p, const ZoneContext &z, uint64 exp, uint64 aaxp, uint8 conlevel, bool resexp
	);

	// Client::SetEXP, first half: level thresholds (PlanSetExp), then AA points (PlanAAGain). level_step is called after
	// every level the thresholds loops step over (Client: UpdateMercLevel), so it interleaves with
	// the exp_for_level calls as before. The caller sends the
	// messages/events, calls SetLevel and then FinalizeSetExp with the level it has afterwards.
	struct SetExpPlan {
		uint16 check_level = 0;
		bool   level_increase = true;
		int8   level_count = 0;
		uint64 set_exp = 0;
		uint8  max_level = 0;          // from ApplyMaxLevel on
		bool   change_level = false;   // GetLevel() != check_level && !(check_level >= max_level), from ApplyMaxLevel on
	};

	SetExpPlan PlanSetExp(uint8 level, uint64 set_exp, const ExpForLevelFn &exp_for_level, const std::function<void()> &level_step);

	// AA points from the AA XP being set. aa_points must be read after PlanSetExp (the threshold hooks may change it).
	struct AAGain {
		bool   gained = false;
		uint32 aa_points = 0;          // unspent AA points after the gain
		uint32 aa_points_gained = 0;
		uint64 set_aaxp = 0;           // remainder after whole points
	};
	AAGain PlanAAGain(uint32 aa_points, uint64 set_aaxp, uint32 max_aaxp);

	// Second half of the plan, run after the caller's AA messages/events: the max level clamp.
	void ApplyMaxLevel(SetExpPlan &plan, uint8 level, uint8 client_max_level, const ExpForLevelFn &exp_for_level);
	uint64 FinalizeSetExp(uint8 level_now, uint8 max_level, uint64 set_exp, const ExpForLevelFn &exp_for_level);

	// Client::SetLevel: practice points for newly reached levels.
	struct LevelTraining {
		uint8  level2;
		uint32 points;
	};
	LevelTraining ApplyLevelTraining(uint8 level2, uint32 points, uint8 set_level);

	// ---- nS-botorigin5: the same kill as Client::AddEXP -> SetEXP -> SetLevel, but on stored values only ----
	// A recipient that is not a Client (the origin character of a linked bot, read from character_data). It runs the
	// very same core functions in the very same order; what stays with the Client wrappers (messages, packets, quest
	// and player events, Lua overrides, evolving items, guild/merc updates, Save) is not done. Preconditions the caller
	// owns: no Lua override of the thresholds (ExpForLevel without Lua), leadership off, XP rate 100, no
	// per-character client max level (CharMaxLevel bucket/qglobal) — see docs in the P5 report.
	struct StoredProgression {
		bool   exp_enabled;
		uint8  level, level2;
		uint16 base_race;
		uint8  class_id;
		uint32 exp, aa_exp;
		uint32 aa_points, aa_points_spent;   // unspent / spent; the spent ones are never changed
		uint32 per_aa;                       // character_data.e_percent_to_aa
		uint32 points;                       // practice points
		bool   leadership_active;            // character_data.leadership_exp_on; not used by the core, the adapter refuses
		                                     // a kill where leadership XP would apply (see Bot::OriginLeadershipApplies)
	};

	struct KillAward {
		bool               changed = false;  // false: XP off, an invalid class/race (Client::SetEXP "EXP not set"), or no gain
		StoredProgression  after{};
		uint8              levels_before = 0;
		bool               level_changed = false;
		uint32             aa_points_gained = 0;
	};

	// Whether leadership XP would apply to a recipient: Client::IsLeadershipEXPOn() as a value function (the recipient's
	// roles are read by the caller). The offline award does not model leadership XP, so the adapter refuses exactly then.
	struct LeadershipRole {
		bool   leadership_active = false;     // character_data.leadership_exp_on
		bool   group_leader = false;          // leads its group
		uint32 group_count = 0;
		bool   in_raid = false;
		bool   raid_leader = false;
		uint32 raid_count = 0;
		uint32 raid_group_id = 0xFFFFFFFF;    // the recipient's raid group, > 11 = none
		bool   raid_group_leader = false;
		uint32 raid_group_count = 0;
	};
	bool LeadershipWouldApply(const LeadershipRole &r);

	// in_add_exp is the share handed to Client::AddEXP (SplitExp's result), conlevel the group con.
	// `z` must be the context of the kill zone for the recipient's level (ZoneContextForLevel).
	KillAward AwardKill(
		const StoredProgression &s, const ZoneContext &z, uint64 in_add_exp, uint8 conlevel,
		const ExpForLevelFn &exp_for_level
	);

} // namespace Experience
