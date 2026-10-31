// Minimal stand-ins for everything zone/exp.cpp touches besides the formulas. Included once inside
// `namespace legacy` and once inside `namespace modern`; the exp.cpp function bodies are pasted in
// verbatim after it (see extract.py). Every side effect is appended to env.log, so the harness
// compares the complete observable behaviour: messages, events, Lua calls, packets, state.
// The real headers (rules, race/class/con constants, Experience::*) are included by harness.cpp.

struct Env;
extern Env *g_env;   // set by the harness to the namespace's own Env

enum ExpSource { Kill = 0, Quest, GM, Rez };
namespace Chat { enum { Red = 13, Yellow = 15, Experience = 17, LeaderShip = 19 }; }
enum StringId {
	AA_CAP = 1, OVER_AA_CAP, GAIN_GROUP_LEADERSHIP_EXP, GAIN_RAID_LEADERSHIP_EXP, MAX_GROUP_LEADERSHIP_POINTS,
	MAX_RAID_LEADERSHIP_POINTS, GAIN_GROUP_LEADERSHIP_POINT, GAIN_RAID_LEADERSHIP_POINT, REZ_REGAIN, GAIN_GROUPXP, GAIN_RAIDEXP, GAIN_XP, GAIN_SINGLE_AA_SINGLE_AA,
	GAIN_SINGLE_AA_MULTI_AA, GAIN_MULTI_AA_MULTI_AA, GAIN_LEVEL, CORPSE_ITEM_LOST, CORPSE_EXP_LOST, GM_GAINXP
};
enum { EVENT_AA_GAIN = 1, EVENT_EXP_GAIN, EVENT_AA_EXP_GAIN, EVENT_LEVEL_UP, EVENT_LEVEL_DOWN };
enum { OP_ExpUpdate = 1, OP_LevelUpdate };
namespace AppearanceType { enum { WhoLevel = 1 }; }
namespace AccountStatus { enum { GMAdmin = 200 }; }
namespace EQ { namespace versions { constexpr uint32 maskUFAndEarlier = 0xFF; } }
namespace PlayerEvent {
	enum { AA_GAIN = 1, LEVEL_GAIN, LEVEL_LOSS };
	struct AAGainedEvent { uint32 aa_gained; };
	struct LevelGainedEvent { uint32 from_level; uint32 to_level; int levels_gained; };
	struct LevelLostEvent { uint32 from_level; uint32 to_level; int levels_lost; };
}

class Client;
class NPC {};
struct Zone;
static Zone *zone;
class Raid;

struct ExpUpdate_Struct { uint32 exp; };
struct LevelUpdate_Struct { uint32 level; uint32 level_old; uint32 exp; };
struct EQApplicationPacket {
	char *pBuffer; int op; size_t size;
	EQApplicationPacket(int o, size_t s) : pBuffer(new char[s]()), op(o), size(s) {}
	~EQApplicationPacket() { delete[] pBuffer; }
};
#ifndef safe_delete
#define safe_delete(x) do { delete (x); (x) = nullptr; } while (0)
#endif

struct ZoneEXPModInfo { float ExpMod; float AAExpMod; };

struct PP {
	uint8 level = 0, level2 = 0;
	uint32 exp = 0, expAA = 0, aapoints = 0, aapoints_spent = 0, points = 0;
	uint32 group_leadership_points = 0, raid_leadership_points = 0, pvp = 0;
	uint32 group_leadership_exp = 0, raid_leadership_exp = 0;
};
struct EPP { uint32 perAA = 0; };

constexpr int MAX_GROUP_MEMBERS = 6;
struct Group {
	Client *members[MAX_GROUP_MEMBERS] = {};
	int mentor_percent = 0; Client *mentoree = nullptr;
	int GetMentorPercent() { return mentor_percent; }
	Client *GetMentoree() { return mentoree; }
};
struct Raid {
	bool leader = false; uint32 group_id = 3; int mentor_percent = 0; Client *mentoree = nullptr;
	bool IsLeader(Client *) { return leader; }
	uint32 GetGroup(Client *) { return group_id; }
	int GetMentorPercent(uint32) { return mentor_percent; }
	Client *GetMentoree(uint32) { return mentoree; }
	void UpdateLevel(const char *, uint8 l);
};

struct Zone {
	struct { float zone_exp_multiplier = 1.0f; } newzone_data;
	bool hotzone = false;
	std::map<uint32, ZoneEXPModInfo> level_exp_mod;
	float exp_modifier = 1.0f, aa_exp_modifier = 1.0f;
	bool IsHotzone() { return hotzone; }
	float GetEXPModifier(Client *) { return exp_modifier; }
	float GetAAEXPModifier(Client *) { return aa_exp_modifier; }
};

// Lua overrides: each can be switched on; every call is logged.
struct LuaCfg {
	bool exp_for_level = false, required_aa = false, set_exp = false, set_aaexp = false;
	uint32 exp_for_level_ret = 0, required_aa_ret = 0; uint64 set_exp_ret = 0, set_aaexp_ret = 0;
	// hooks that read and change the client: at the hook_at-th GetEXPForLevel call (1-based) and/or on EVENT_AA_GAIN
	int hook_at = 0; int hook_per_aa = -1; int hook_aa_points = -1; int event_aa_points = -1;
};

struct Env {
	std::vector<std::string> log;
	Zone zone;
	LuaCfg lua;
	bool leadership_on = false;
	Group group; Raid raid; bool has_group = false, has_raid = false;
	bool xp_enabled = true, merc = false; int hook_calls = 0;
	void add(const std::string &s) { log.push_back(s); }
};

inline std::string fmtv(const char *f, va_list ap)
{
	char b[512]; vsnprintf(b, sizeof b, f, ap); return b;
}
inline std::string cat(const char *tag, std::initializer_list<unsigned long long> v)
{
	std::string s = tag; for (auto x : v) { s += ' '; s += std::to_string(x); } return s;
}

class LuaParser {
public:
	static LuaParser *Instance() { static LuaParser p; return &p; }
	uint32 GetEXPForLevel(Client *c, uint16 l, bool &ign);
	uint32 GetRequiredAAExperience(Client *, bool &ign) {
		g_env->add("lua.GetRequiredAAExperience");
		ign = g_env->lua.required_aa; return g_env->lua.required_aa_ret;
	}
	uint64 SetEXP(Client *, ExpSource, uint64 cur, uint64 set, bool rez, bool &ign) {
		g_env->add(cat("lua.SetEXP", {cur, set, (unsigned)rez}));
		ign = g_env->lua.set_exp; return g_env->lua.set_exp_ret;
	}
	uint64 SetAAEXP(Client *, ExpSource, uint64 cur, uint64 set, bool rez, bool &ign) {
		g_env->add(cat("lua.SetAAEXP", {cur, set, (unsigned)rez}));
		ign = g_env->lua.set_aaexp; return g_env->lua.set_aaexp_ret;
	}
};
struct QuestParse {
	bool PlayerHasQuestSub(int) { return true; }
	void EventPlayer(int e, Client *c, std::string a, int);
};
struct QServStub { void SendQuery(const char *q) { g_env->add(std::string("qs ") + q); } };
struct PlayerEventLogs { bool IsEventEnabled(int) { return true; } static PlayerEventLogs *Instance() { static PlayerEventLogs p; return &p; } };
struct GuildMgrStub { void SendToWorldMemberLevelUpdate(uint32 g, uint8 l, std::string n) { g_env->add(cat("guild.level", {g, l}) + " " + n); } };

struct BotStub { static void LevelBotWithClient(Client *, uint8 l, bool b) { g_env->add(cat("Bot.LevelBotWithClient", {l, (unsigned)b})); } };
using Bot = BotStub;


inline char *ConvertArray(uint32 i, char *s) { sprintf(s, "%u", i); return s; }

class Client {
public:
	using ExpSourceT = ExpSource;
	static void setEnv(Env *e) { g_env = e; zone = &e->zone; }
	PP m_pp; EPP m_epp; int XPRate = 100;
	uint8 level = 1; uint16 base_race = 1; uint8 class_ = 1;
	uint32 m_ClientVersionBit = 0; uint8 client_max_level = 0; int admin = 0; bool gm = false;
	uint32 hp = 500; const char *tag = "self";

	// state of the mock
	bool IsEXPEnabled() const { return g_env->xp_enabled; }
	uint8 GetLevel() const { return level; }
	uint16 GetBaseRace() const { return base_race; }
	uint8 GetClass() const { return class_; }
	uint32 GetEXP() const { return m_pp.exp; }
	uint32 GetAAXP() const { return m_pp.expAA; }
	int GetSpentAA() { return m_pp.aapoints_spent; }
	int GetAAPoints() { return m_pp.aapoints; }
	uint8 GetClientMaxLevel() const { return client_max_level; }
	bool IsLeadershipEXPOn() { return g_env->leadership_on; }
	Group *GetGroup() { return g_env->has_group ? &g_env->group : nullptr; }
	Raid *GetRaid() { return g_env->has_raid ? &g_env->raid : nullptr; }
	uint32 GetGroupPoints() { return m_pp.group_leadership_points; }
	const char *GetCleanName() { return "Mock"; }
	const char *GetName() { return "Mock"; }
	uint32 CharacterID() { return 42; }
	int GetMercenaryID() { return g_env->merc ? 7 : 0; }
	bool IsRaidGrouped() { return g_env->has_raid; }
	bool GetGM() { return gm; }
	uint32 GuildID() { return 9; }
	bool IsInAGuild() { return true; }

	// effects: all logged
	uint32 GetRaidEXP() { return m_pp.raid_leadership_exp; }
	uint32 GetGroupEXP() { return m_pp.group_leadership_exp; }
	void SendLeadershipEXPUpdate() { g_env->add(cat("SendLeadershipEXPUpdate", {m_pp.group_leadership_points, m_pp.group_leadership_exp, m_pp.raid_leadership_points, m_pp.raid_leadership_exp}) + (std::string(" ") + tag)); }
	void SetAAPoints(uint32 v) { m_pp.aapoints = v; }                 // Lua_Client::SetAAPoints
	void SetAAEXPPercentage(uint32 v) { m_epp.perAA = v; }            // Lua_Client::SetAAEXPPercentage
	uint32 GetAAPercent() const { return m_epp.perAA; }
	void SetLeadershipEXP(uint64 group_exp, uint64 raid_exp);
	void AddLeadershipEXP(uint64 group_exp, uint64 raid_exp);
	void Message(int t, const char *f, ...) { va_list ap; va_start(ap, f); g_env->add("msg " + std::to_string(t) + " " + fmtv(f, ap)); va_end(ap); }
	template <class... A> void MessageString(int t, int id, A... a) {
		std::string s = "msgstr " + std::to_string(t) + " " + std::to_string(id);
		((s += std::string(" ") + a), ...);
		g_env->add(s + (std::string(" ") + tag));
	}
	void ProcessEvolvingItem(uint64 x, NPC *) { g_env->add(cat("ProcessEvolvingItem", {x})); }
	void UpdateMercLevel() { g_env->add("UpdateMercLevel"); }
	void SendSound() { g_env->add("SendSound"); }
	template <class T> void RecordPlayerEventLog(int t, const T &) { g_env->add("pel " + std::to_string(t)); }
	void SendAlternateAdvancementStats() { g_env->add("SendAAStats"); }
	void FastQueuePacket(EQApplicationPacket **p) {
		g_env->add(cat("FastQueue", {(unsigned)(*p)->op, ((ExpUpdate_Struct *)(*p)->pBuffer)->exp})); safe_delete(*p);
	}
	void QueuePacket(EQApplicationPacket *p) {
		auto *lu = (LevelUpdate_Struct *)p->pBuffer; g_env->add(cat("QueueLevelUpdate", {lu->level, lu->level_old, lu->exp}));
	}
	void SendAppearancePacket(int, int v) { g_env->add(cat("SendAppearance", {(unsigned)v})); }
	void CalcBonuses() { g_env->add("CalcBonuses"); }
	uint32 CalcMaxHP() { return 1000 + level * 10; }
	uint32 GetHP() { return hp; }
	void SetHP(uint32 v) { hp = v; g_env->add(cat("SetHP", {v})); }
	uint32 CalcMaxMana() { return 2000 + level; }
	void SetMana(uint32 v) { g_env->add(cat("SetMana", {v})); }
	void SendHPUpdate() { g_env->add("SendHPUpdate"); }
	void UpdateWho() { g_env->add("UpdateWho"); }
	void SetPVP(bool b) { g_env->add(cat("SetPVP", {(unsigned)b})); }
	void DoGuildTributeUpdate() { g_env->add("DoGuildTributeUpdate"); }
	void DoTributeUpdate() { g_env->add("DoTributeUpdate"); }
	void Save() { g_env->add("Save"); }
	void AutoGrantAAPoints() { g_env->add("AutoGrantAAPoints"); }

	// the functions under test (legacy and modern declarations; the pasted bodies define what they use)
	void AddEXP(ExpSource exp_source, uint64 in_add_exp, uint8 conlevel = 0xFF, bool resexp = false, NPC *npc = nullptr);
	void SetEXP(ExpSource exp_source, uint64 set_exp, uint64 set_aaxp, bool resexp = false, NPC *npc = nullptr);
	void SetLevel(uint8 set_level, bool command = false);
	uint32 GetEXPForLevel(uint16 check_level);
	uint32 GetRequiredAAExperience();
	void CalculateNormalizedAAExp(uint64 &add_aaxp, uint8 conlevel, bool resexp);
	void CalculateStandardAAExp(uint64 &add_aaxp, uint8 conlevel, bool resexp);
	void CalculateLeadershipExp(uint64 &add_exp, uint8 conlevel);
	void CalculateExp(uint64 in_add_exp, uint64 &add_exp, uint64 &add_aaxp, uint8 conlevel, bool resexp);
	Experience::Progression GetExpProgression() const;
	Experience::ZoneContext GetExpZoneContext();
	Experience::LeadershipInput GetExpLeadershipInput(uint8 conlevel, bool resexp, Client *&mentoree);
	void ApplyLeadershipOutcome(const Experience::LeadershipOutcome &o, Client *mentoree);
};


inline void Raid::UpdateLevel(const char *, uint8 l) { g_env->add(cat("Raid.UpdateLevel", {l})); }
static QuestParse g_parse; static QuestParse *parse = &g_parse;
static QServStub g_qserv; static QServStub *QServ = &g_qserv;
static GuildMgrStub guild_mgr;

inline uint32 LuaParser::GetEXPForLevel(Client *c, uint16 l, bool &ign)
{
	g_env->add(cat("lua.GetEXPForLevel", {l, c->GetAAPercent(), (unsigned)c->GetAAPoints(), c->GetAAXP(), c->GetEXP()}));
	if (++g_env->hook_calls == g_env->lua.hook_at) {
		if (g_env->lua.hook_per_aa >= 0) c->SetAAEXPPercentage(g_env->lua.hook_per_aa);
		if (g_env->lua.hook_aa_points >= 0) c->SetAAPoints(g_env->lua.hook_aa_points);
	}
	ign = g_env->lua.exp_for_level; return g_env->lua.exp_for_level_ret;
}
inline void QuestParse::EventPlayer(int e, Client *c, std::string a, int)
{
	g_env->add("event " + std::to_string(e) + " " + a);
	if (e == EVENT_AA_GAIN && g_env->lua.event_aa_points >= 0) c->SetAAPoints(g_env->lua.event_aa_points);
}
