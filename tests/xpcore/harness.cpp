// Numeric/behaviour regression for the experience refactoring (zone/exp.cpp -> zone/experience.*).
//
// The same scenarios are run through two copies of the Client XP functions, compiled against the same
// mock (mock.h): `legacy` = the exp.cpp function bodies as of the baseline commit, `modern` = the
// bodies of the working tree (wrappers + the real Experience:: core from zone/experience.cpp).
// Both write every side effect into a log; the logs and the final progression state must be identical.
// The legacy results are also recorded (record/check) as the golden table in golden.txt.
//
//   xp_regression record golden.txt   write the legacy results
//   xp_regression check golden.txt    compare legacy vs modern per scenario, and both against golden.txt
#define LUA_EQEMU
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "common/types.h"
#include "common/rulesys.h"
#include "common/features.h"
#include "common/emu_constants.h"
#include "common/races.h"
#include "common/classes.h"
#include "common/strings.h"
#include "common/eqemu_logsys.h"
#include "common/eqemu_logsys_log_aliases.h"
#include "zone/experience.h"
#include <fmt/format.h>
#include <type_traits>

namespace legacy {
#include "mock.h"
#include "legacy.inc"
	Env *g_env = nullptr;
}
namespace modern {
#include "mock.h"
#include "modern.inc"
	Env *g_env = nullptr;
}

struct Rng {
	uint64 s = 0x9E3779B97F4A7C15ull;
	uint64 next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
	uint64 below(uint64 n) { return next() % n; }
	bool chance(int pct) { return below(100) < (uint64)pct; }
	template <class T> T pick(std::initializer_list<T> l) { return *(l.begin() + below(l.size())); }
};

using Rules = std::vector<std::pair<const char *, const char *>>;
static const std::vector<Rules> PROFILES = {
	{},  // server defaults
	{{"Character:ExpMultiplier", "0.65"}, {"Character:AAExpMultiplier", "0.65"}, {"AA:ExpPerPoint", "23976503"}},  // live-like
	{{"AA:NormalizedAAEnabled", "true"}, {"AA:NormalizedAANumberOfWhiteConPerAA", "20"}},
	{{"AA:ModernAAScalingEnabled", "true"}, {"AA:ModernAAScalingStartPercent", "300"}, {"AA:ModernAAScalingAAMinimum", "5"}, {"AA:ModernAAScalingAALimit", "100"}},
	{{"AA:UnusedAAPointCap", "10"}, {"AA:MaxAAEXPPerKill", "5000"}, {"AA:SoundForAAEarned", "true"}, {"QueryServ:PlayerLogAARate", "true"}},
	{{"Character:UseXPConScaling", "false"}, {"Character:FinalExpMultiplier", "1.5"}, {"Character:ExpMultiplier", "-1"}, {"Zone:HotZoneBonus", "0.25"}},
	{{"Zone:LevelBasedEXPMods", "true"}, {"Character:EnableCharacterEXPMods", "true"}, {"Character:UseRaceClassExpBonuses", "false"}},
	{{"Character:ExperiencePercentCapPerKill", "10"}, {"Character:UseOldRaceExpPenalties", "true"}, {"Character:UseOldClassExpPenalties", "true"}},
	{{"Character:MaxExpLevel", "68"}, {"Character:DeathItemLossLevel", "10"}, {"Character:DeathExpLossLevel", "20"}, {"Character:ShowExpValues", "2"}},
	{{"Character:KeepLevelOverMax", "true"}, {"Character:MaxLevel", "60"}, {"Character:ShowExpValues", "1"}, {"Bots:Enabled", "true"}, {"Bots:BotLevelsWithOwner", "true"}},
	{{"Character:KillsPerGroupLeadershipAA", "0"}, {"Character:KillsPerRaidLeadershipAA", "0"}},
	{{"Character:KillsPerGroupLeadershipAA", "250"}, {"Character:KillsPerRaidLeadershipAA", "1100"}, {"Character:GreenModifier", "3"}, {"Character:WhiteModifier", "130"}, {"Character:RedModifier", "190"}},
	{{"Character:ExpMultiplier", "0.65"}, {"Character:AAExpMultiplier", "0.65"}, {"Zone:LevelBasedEXPMods", "true"}, {"AA:NormalizedAAEnabled", "true"}, {"Character:ExperiencePercentCapPerKill", "5"}, {"AA:UnusedAAPointCap", "3"}},
};

static void applyProfile(size_t i)
{
	RuleManager::Instance()->ResetRules();
	for (auto &r : PROFILES[i]) {
		if (!RuleManager::Instance()->SetRule(r.first, r.second)) {
			fprintf(stderr, "unknown rule %s\n", r.first);
			exit(2);
		}
	}
}

struct Scn {
	size_t profile; int op;  // 0 AddEXP, 1 SetEXP, 2 SetLevel, 3 EXPForLevel sweep
	uint8 level, level2; uint16 race; uint8 cls;
	uint32 exp, aaexp, aapoints, spent, points, perAA; int xprate;
	bool xp_on, merc, gm; uint8 client_max_level; uint32 versionbit;
	float zem; bool hotzone; int lvlmod_kind; float exp_mod, aa_mod;
	int grp_size; bool leadership; int grp_mode;  // 0 none, 1 group, 2 raid leader, 3 raid member
	int mentor_pct; bool has_mentor; uint8 mentor_level; uint32 mentor_pts, group_pts, raid_pts;
	bool lua; int lua_kind; uint32 lua_ret_a; uint64 lua_ret_b;
	int hook_at, hook_per_aa, hook_aa_points, event_aa_points; uint32 lead_gexp, lead_rexp;
	uint64 lead_add_g, lead_add_r;
	// op args
	uint64 in_exp; uint8 con; bool resexp; int source; uint64 set_exp, set_aaxp; uint8 set_level;
};

static uint64 fnv(uint64 h, const std::string &s)
{
	for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
	return h;
}

template <class C, class E>
static std::string run(E &env, const Scn &s)
{
	env = E{};
	env.xp_enabled = s.xp_on; env.merc = s.merc; env.leadership_on = s.leadership;
	env.zone.newzone_data.zone_exp_multiplier = s.zem; env.zone.hotzone = s.hotzone;
	env.zone.exp_modifier = s.exp_mod; env.zone.aa_exp_modifier = s.aa_mod;
	if (s.lvlmod_kind == 1) env.zone.level_exp_mod[s.level] = {1.0f, 1.0f};
	if (s.lvlmod_kind == 2) env.zone.level_exp_mod[s.level] = {1.2f, 0.8f};
	if (s.lvlmod_kind == 3) env.zone.level_exp_mod[s.level] = {0.0f, 0.5f};
	if (s.lvlmod_kind == 4) env.zone.level_exp_mod[s.level] = {0.75f, 0.0f};
	env.has_group = s.grp_mode == 1; env.has_raid = s.grp_mode >= 2;

	C me, mentor;
	mentor.tag = "mentor"; mentor.level = s.mentor_level; mentor.m_pp.group_leadership_points = s.mentor_pts;
	for (int i = 0; i < s.grp_size && i < 6; i++) env.group.members[i] = &mentor;
	env.group.mentor_percent = s.mentor_pct; env.group.mentoree = s.has_mentor ? &mentor : nullptr;
	env.raid.leader = s.grp_mode == 2; env.raid.mentor_percent = s.mentor_pct; env.raid.mentoree = s.has_mentor ? &mentor : nullptr;
	env.lua = {};
	if (s.lua) {
		env.lua.exp_for_level = s.lua_kind & 1; env.lua.exp_for_level_ret = s.lua_ret_a;
		env.lua.required_aa = s.lua_kind & 2; env.lua.required_aa_ret = s.lua_ret_a / 2 + 1;
		env.lua.set_exp = s.lua_kind & 4; env.lua.set_exp_ret = s.lua_ret_b;
		env.lua.set_aaexp = s.lua_kind & 8; env.lua.set_aaexp_ret = s.lua_ret_b / 3;
	}

	env.lua.hook_at = s.hook_at; env.lua.hook_per_aa = s.hook_per_aa; env.lua.hook_aa_points = s.hook_aa_points; env.lua.event_aa_points = s.event_aa_points;
	me.m_pp.group_leadership_exp = s.lead_gexp; me.m_pp.raid_leadership_exp = s.lead_rexp;
	me.level = s.level; me.m_pp.level = s.level; me.m_pp.level2 = s.level2; me.base_race = s.race; me.class_ = s.cls;
	me.m_pp.exp = s.exp; me.m_pp.expAA = s.aaexp; me.m_pp.aapoints = s.aapoints; me.m_pp.aapoints_spent = s.spent;
	me.m_pp.points = s.points; me.m_epp.perAA = s.perAA; me.XPRate = s.xprate; me.gm = s.gm; me.admin = s.gm ? 250 : 0;
	me.client_max_level = s.client_max_level; me.m_ClientVersionBit = s.versionbit;
	me.m_pp.group_leadership_points = s.group_pts; me.m_pp.raid_leadership_points = s.raid_pts;
	C::setEnv(&env);

	switch (s.op) {
	case 0: me.AddEXP(static_cast<typename C::ExpSourceT>(s.source), s.in_exp, s.con, s.resexp); break;
	case 1: me.SetEXP(static_cast<typename C::ExpSourceT>(s.source), s.set_exp, s.set_aaxp, s.resexp); break;
	case 2: me.SetLevel(s.set_level); break;
	case 4: me.AddLeadershipEXP(s.lead_add_g, s.lead_add_r); mentor.AddLeadershipEXP(s.lead_add_r, s.lead_add_g); break;
	case 3:
		for (int l = 0; l < 130; l++) env.add(std::to_string(l) + ":" + std::to_string(me.GetEXPForLevel(l)));
		env.add("aa:" + std::to_string(me.GetRequiredAAExperience()));
		break;
	}

	std::string out;
	for (auto &l : env.log) { out += l; out += '\n'; }
	out += fmt::format("state lvl={} lvl2={} ppl={} exp={} aaexp={} aap={} spent={} pts={} perAA={} gl={} rl={} gx={} rx={} hp={}\n", me.level,
		me.m_pp.level2, me.m_pp.level, me.m_pp.exp, me.m_pp.expAA, me.m_pp.aapoints, me.m_pp.aapoints_spent, me.m_pp.points,
		me.m_epp.perAA, me.m_pp.group_leadership_points, me.m_pp.raid_leadership_points, me.m_pp.group_leadership_exp, me.m_pp.raid_leadership_exp, me.hp);
	out += fmt::format("mentor gl={} rl={} gx={} rx={}\n", mentor.m_pp.group_leadership_points, mentor.m_pp.raid_leadership_points, mentor.m_pp.group_leadership_exp, mentor.m_pp.raid_leadership_exp);
	return out;
}

// threshold oracle: the baseline (legacy) GetEXPForLevel under the scenario's rule profile
static uint32 baseThr(const Scn &s, int level)
{
	legacy::Env oe; legacy::Client c;
	c.base_race = s.race; c.class_ = s.cls;
	legacy::Client::setEnv(&oe);
	return c.GetEXPForLevel(level);
}

static Scn randomScenario(Rng &r, size_t idx)
{
	Scn s{};
	s.profile = r.below(PROFILES.size());
	int k = r.below(100);
	s.op = k < 58 ? 0 : k < 84 ? 1 : k < 92 ? 2 : k < 96 ? 3 : 4;
	s.level = r.chance(70) ? 1 + r.below(70) : r.pick<int>({1, 2, 50, 51, 52, 59, 60, 61, 65, 66, 68, 69, 70, 71, 72, 75, 90});
	s.level2 = r.chance(50) ? 0 : (uint8)(s.level + r.pick<int>({-3, 0, 2, 5}));
	s.race = r.pick<int>({1, 2, 4, 9, 10, 11, 128, 130});
	s.cls = 1 + r.below(16);
	applyProfile(s.profile);
	uint32 lo = baseThr(s, s.level), hi = baseThr(s, s.level + 1);
	s.exp = lo + (uint32)(r.below(1000) * (uint64)(hi > lo ? hi - lo : 1) / 1000);
	uint32 req = 23976503;
	s.aaexp = r.chance(30) ? 0 : (uint32)(r.below(1000) * (uint64)req / 1000);
	s.aapoints = r.pick<int>({0, 0, 1, 2, 3, 4, 5, 9, 10, 11, 50, 400});
	s.spent = r.pick<int>({0, 4, 30, 99, 100, 101, 250});
	s.points = r.pick<int>({0, 5, 100});
	s.perAA = r.pick<int>({0, 0, 25, 50, 75, 100, 101, 250});
	s.xprate = r.pick<int>({100, 100, 100, 0, 50, 200});
	s.xp_on = !r.chance(5); s.merc = r.chance(20); s.gm = r.chance(10);
	s.client_max_level = r.pick<int>({0, 0, 0, 55, 60, 65, 69});
	s.versionbit = r.pick<int>({0, 1, 0xFF});
	s.zem = r.pick<float>({1.0f, 1.0f, 0.5f, 1.5f, -1.0f, 2.0f, 0.0f}); s.hotzone = r.chance(25);
	s.lvlmod_kind = r.below(5); s.exp_mod = r.pick<float>({1.0f, 1.25f, 0.0f}); s.aa_mod = r.pick<float>({1.0f, 0.75f});
	s.grp_mode = r.pick<int>({0, 1, 1, 2, 3});
	s.grp_size = 1 + r.below(6);
	s.leadership = s.grp_mode && r.chance(60);
	s.mentor_pct = r.pick<int>({0, 30, 100}); s.has_mentor = r.chance(60); s.mentor_level = r.pick<int>({20, 40, 52, 65});
	s.mentor_pts = r.pick<int>({0, 3, 4, 5, 6, 7, 8, 10}); s.group_pts = r.pick<int>({0, 3, 4, 5, 6, 7, 8, 10}); s.raid_pts = r.pick<int>({0, 5, 6, 9, 10, 11});
	s.lua = r.chance(10); s.lua_kind = 1 + r.below(15); s.lua_ret_a = r.below(40000000); s.lua_ret_b = r.below(900000000);

	uint64 formula = (uint64)s.level * s.level * 75 * 35 / 10;
	s.in_exp = r.pick<uint64>({0, 1, 100, formula, formula, formula * 3, formula * 40, formula * 5000, 4000000000ull, 90000000000ull});
	s.con = r.pick<int>({0xFF, 0xFF, ConsiderColor::Gray, ConsiderColor::Green, ConsiderColor::LightBlue, ConsiderColor::DarkBlue,
		ConsiderColor::White, ConsiderColor::Yellow, ConsiderColor::Red});
	s.resexp = r.chance(8); s.source = r.below(4);
	uint32 nxt = baseThr(s, s.level + 3);
	s.set_exp = r.pick<uint64>({s.exp, (uint64)s.exp + 1, (uint64)lo, (uint64)(lo ? lo - 1 : 0), (uint64)hi, (uint64)hi + 5, (uint64)nxt,
		(uint64)baseThr(s, s.level + 11), (uint64)(s.exp / 2), 0ull, 4000000000ull, 9000000000ull});
	s.set_aaxp = r.pick<uint64>({s.aaexp, (uint64)req - 1, (uint64)req, (uint64)req + 7, 3ull * req, (uint64)40 * req + 5, 0ull,
		(uint64)req * 200});
	s.set_level = r.pick<int>({1, 2, 10, 49, 50, 51, 52, 60, 70, 71, 80, s.level, s.level + 1, s.level - 1});
	s.hook_at = r.pick<int>({0, 0, 1, 2, 3, 5}); s.hook_per_aa = r.pick<int>({-1, -1, 0, 50, 100, 250});
	s.hook_aa_points = r.pick<int>({-1, -1, 0, 5, 20, 400}); s.event_aa_points = r.pick<int>({-1, -1, -1, 0, 15});
	s.lead_gexp = r.pick<int>({0, 500, 999}); s.lead_rexp = r.pick<int>({0, 1500, 1999});
	s.lead_add_g = r.pick<uint64>({0, 1, 500, 1000, 2500, 70000}); s.lead_add_r = r.pick<uint64>({0, 1, 500, 2000, 4500, 90000});
	(void)idx;
	return s;
}

// ---- nS-botorigin5: the offline award (Experience::AwardKill, what a linked bot books for its origin) must end in exactly
// the progression state the Client path (AddEXP -> SetEXP -> SetLevel) ends in, for the same inputs. Only scenarios
// without things the offline path documents as out of scope: Lua overrides/hooks, leadership, XP rate != 100, client max level.
static std::map<std::string, uint64> parseState(const std::string &out)
{
	std::map<std::string, uint64> m;
	size_t p = out.find("state ");
	size_t e = out.find('\n', p);
	std::string line = out.substr(p + 6, e - p - 6);
	size_t i = 0;
	while (i < line.size()) {
		size_t sp = line.find(' ', i); if (sp == std::string::npos) sp = line.size();
		std::string kv = line.substr(i, sp - i); size_t eq = kv.find('=');
		if (eq != std::string::npos) m[kv.substr(0, eq)] = strtoull(kv.c_str() + eq + 1, nullptr, 10);
		i = sp + 1;
	}
	return m;
}

static int offlineProof(size_t count)
{
	Rng rng; rng.s = 0xA5A5A5A5DEADBEEFull;
	modern::Env me;
	size_t done = 0, mism = 0, leveled = 0, aa = 0, noop = 0, off = 0, l51 = 0, cap = 0;
	for (size_t i = 0; done < count; i++) {
		Scn s = randomScenario(rng, i);
		s.op = 0; s.lua = false; s.leadership = false; s.grp_mode = 0; s.hook_at = 0; s.hook_per_aa = -1; s.hook_aa_points = -1;
		s.event_aa_points = -1; s.xprate = 100; s.client_max_level = 0; s.resexp = false; s.source = 0;
		applyProfile(s.profile);
		std::string client_out = run<modern::Client>(me, s);
		auto c = parseState(client_out);

		// the offline path: same stored values, same kill-zone context (built by the shared KillZoneContext on the same env)
		modern::Client dummy; modern::Client::setEnv(&me);
		Experience::StoredProgression st{};
		st.exp_enabled = s.xp_on; st.level = s.level; st.level2 = s.level2; st.base_race = s.race; st.class_id = s.cls;
		st.exp = s.exp; st.aa_exp = s.aaexp; st.aa_points = s.aapoints; st.aa_points_spent = s.spent; st.per_aa = s.perAA; st.points = s.points;
		// run() reset the env for this scenario; rebuild the zone parts it reads
		me.zone.newzone_data.zone_exp_multiplier = s.zem; me.zone.hotzone = s.hotzone;
		me.zone.exp_modifier = s.exp_mod; me.zone.aa_exp_modifier = s.aa_mod;
		me.zone.level_exp_mod.clear();
		if (s.lvlmod_kind == 1) me.zone.level_exp_mod[s.level] = {1.0f, 1.0f};
		if (s.lvlmod_kind == 2) me.zone.level_exp_mod[s.level] = {1.2f, 0.8f};
		if (s.lvlmod_kind == 3) me.zone.level_exp_mod[s.level] = {0.0f, 0.5f};
		if (s.lvlmod_kind == 4) me.zone.level_exp_mod[s.level] = {0.75f, 0.0f};
		auto z = modern::KillZoneContext(s.level, s.exp_mod, s.aa_mod);
		auto award = Experience::AwardKill(st, z, s.in_exp, s.con, [&](uint16 l) { return Experience::ExpForLevel(l, s.race, s.cls); });

		bool ok = c["lvl"] == award.after.level && c["lvl2"] == award.after.level2 && c["exp"] == award.after.exp &&
			c["aaexp"] == award.after.aa_exp && c["aap"] == award.after.aa_points && c["spent"] == award.after.aa_points_spent &&
			c["pts"] == award.after.points && c["perAA"] == award.after.per_aa;
		if (!ok && ++mism <= 5) {
			fprintf(stderr, "OFFLINE MISMATCH scenario %zu profile %zu lvl %d con %d in_exp %llu\n client: lvl=%llu lvl2=%llu exp=%llu aaexp=%llu aap=%llu pts=%llu perAA=%llu\n offline: lvl=%d lvl2=%d exp=%u aaexp=%u aap=%u pts=%u perAA=%u\n",
				i, s.profile, s.level, s.con, (unsigned long long)s.in_exp, (unsigned long long)c["lvl"], (unsigned long long)c["lvl2"], (unsigned long long)c["exp"], (unsigned long long)c["aaexp"], (unsigned long long)c["aap"], (unsigned long long)c["pts"], (unsigned long long)c["perAA"],
				award.after.level, award.after.level2, award.after.exp, award.after.aa_exp, award.after.aa_points, award.after.points, award.after.per_aa);
		}
		if (award.level_changed) leveled++;
		if (award.aa_points_gained) aa++;
		if (!award.changed) noop++;
		if (!s.xp_on) off++;
		if (award.after.level == 51 && s.level == 50) l51++;
		if (award.after.exp != s.exp && award.after.exp < s.exp) cap++;
		done++;
	}
	printf("offline proof: %zu scenarios (AddEXP without Lua/leadership/hooks): level changes %zu, AA point gains %zu, 50->51 %zu, XP off %zu, no-op %zu\n", done, leveled, aa, l51, off, noop);
	printf("offline vs client path mismatches: %zu\n", mism);
	return mism ? 1 : 0;
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "usage: %s record|check golden.txt [count]\n", argv[0]); return 2; }
	if (std::string(argv[1]) == "offline") return offlineProof(argc > 3 ? atoi(argv[3]) : 60000);
	const bool record = std::string(argv[1]) == "record";
	const size_t count = argc > 3 ? atoi(argv[3]) : 120000;

	std::vector<std::string> golden;
	if (!record) {
		std::ifstream f(argv[2]); std::string l;
		while (std::getline(f, l)) golden.push_back(l);
	}

	Rng rng;
	legacy::Env le; modern::Env me;
	uint64 acc = 14695981039346656037ull, acc2 = acc;
	std::vector<std::string> out2;
	size_t mismatches = 0, line = 0;
	std::map<std::string, size_t> ops;
	size_t hook_mut = 0, ev_mut = 0, aa_gain = 0, lvl_up = 0, lvl_down = 0, leader = 0, lua_calls = 0, applied = 0, l51 = 0, multi = 0, gray = 0, off = 0, capped = 0;

	std::vector<std::string> out;
	for (size_t i = 0; i < count; i++) {
		Scn s = randomScenario(rng, i);
		applyProfile(s.profile);
		std::string a = run<legacy::Client>(le, s);
		std::string b = run<modern::Client>(me, s);
		if (a != b) {
			if (++mismatches <= 6) {
				size_t p = 0; while (p < a.size() && p < b.size() && a[p] == b[p]) p++;
				size_t st = a.rfind('\n', p ? p - 1 : 0); st = (st == std::string::npos) ? 0 : st;
				size_t s2 = st > 400 ? st - 400 : 0;
				fprintf(stderr, "MISMATCH scenario %zu (profile %zu op %d level %d lua %d kind %d) first diff at byte %zu\n--- legacy\n%s\n--- modern\n%s\n\n", i, s.profile, s.op, s.level, s.lua, s.lua_kind, p, a.substr(s2, 900).c_str(), b.substr(s2, 900).c_str());
			}
		}
		acc = fnv(acc, a);
		acc2 = fnv(acc2, b);
		if (a.find("msgstr 17 12") != std::string::npos || a.find("msgstr 17 11") != std::string::npos || a.find("msgstr 17 10") != std::string::npos) aa_gain++;
		if (a.find("QueueLevelUpdate") != std::string::npos) lvl_up++;
		if (a.find("SendLeadershipEXPUpdate") != std::string::npos) leader++;
		if (s.lua) lua_calls++;
		{ size_t n = 0, q = 0; while ((q = a.find("lua.GetEXPForLevel", q)) != std::string::npos) { n++; q++; } if (s.hook_at && (s.hook_per_aa >= 0 || s.hook_aa_points >= 0) && n >= (size_t)s.hook_at) hook_mut++; }
		if (s.event_aa_points >= 0 && a.find("event 1 ") != std::string::npos) ev_mut++;
		if (a.find("QueueLevelUpdate 51 ") != std::string::npos) l51++;
		if (a.find("Welcome to level") != std::string::npos) multi++;
		if (s.op == 0 && s.con == ConsiderColor::Gray) gray++;
		if (s.op == 0 && !s.xp_on) off++;
		if (a.find("msgstr 13 ") != std::string::npos) capped++;
		if (a.find("Save") != std::string::npos) applied++;
		ops[std::to_string(s.op)]++;
		if ((i + 1) % 1000 == 0) { out.push_back(fmt::format("{} {:016x}", i + 1, acc)); out2.push_back(fmt::format("{} {:016x}", i + 1, acc2)); }
	}
	(void)lvl_down; (void)line;

	if (record) {
		std::ofstream f(argv[2]);
		for (auto &l : out) f << l << "\n";
		printf("recorded %zu scenarios, %zu checkpoints\n", count, out.size());
	} else {
		size_t gm = 0;
		for (size_t i = 0; i < out.size() && i < golden.size(); i++) if (out[i] != golden[i] || out2[i] != golden[i]) gm++;
		if (golden.size() != out.size()) { gm++; fprintf(stderr, "golden has %zu checkpoints, run %zu\n", golden.size(), out.size()); }
		printf("golden checkpoint mismatches (legacy and modern vs recorded legacy results): %zu\n", gm);
		mismatches += gm;
	}
	printf("scenarios %zu: AddEXP %zu SetEXP %zu SetLevel %zu EXPForLevel-sweep %zu AddLeadershipEXP %zu\n", count, ops["0"], ops["1"], ops["2"], ops["3"], ops["4"]);
	printf("coverage: AA-gain msgs %zu, SetLevel calls %zu (into 51: %zu), multi-level welcomes %zu, leadership point/rest updates %zu, Lua-override scenarios %zu, gray con %zu, XP off %zu, AA-cap msgs %zu, hook-mutation scenarios %zu, AA_GAIN-event mutations %zu\n", aa_gain, lvl_up, l51, multi, leader, lua_calls, gray, off, capped, hook_mut, ev_mut);
	printf("legacy vs modern mismatches: %zu\n", mismatches);
	return mismatches ? 1 : 0;
}
