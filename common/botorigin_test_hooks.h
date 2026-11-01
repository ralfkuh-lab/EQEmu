#pragma once

// nS-botorigin acceptance 2: fault hooks for the ISOLATED TEST STACK only.
//
// Compiled in only with -DBOTORIGIN_TEST_HOOKS (separate build dir build-hooks/, never deployed live). Without the flag
// BOTORIGIN_HOOK(...) expands to nothing and this header declares nothing: the default build has no hook code, no hook
// symbol and no hook string (checked with nm/strings and a preprocessor comparison, see the acceptance report).
//
// Control at runtime by files in the hook directory ($BOTORIGIN_HOOK_DIR, default "botorigin_hooks" relative to the
// server's working directory, i.e. ~/server/botorigin_hooks in the test container). One file per hook, read when the
// hook site runs; every firing is logged as "BOTORIGIN_HOOK [<name>] ...". All processes of the stack share the
// directory; a first line "@world" or "@zone" limits a hook file to that process type.
//   Armed(name)       file exists (it is not consumed)
//   Take(name)        one-shot: content "<n>" (default 1) firings, decremented, file removed at 0; "*" = every time
//   Next(name)        token script: removes and returns the first whitespace-separated token ("" = not armed / empty)
//   Int(name, def)    integer content (default when missing / not a number)
//   Text(name)        the content (first line after an optional scope line), trimmed
//   DbFail(query)     file "dbfail": lines "<n|*> <substring>"; a query containing the substring fails as an injected
//                     error 1146 (counted like a real failure: process counter, thread probe, MySQL error log)
#ifdef BOTORIGIN_TEST_HOOKS

#include "common/eqemu_logsys.h"

#include <fmt/format.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace BotOriginHook {

inline std::mutex& Mutex()
{
	static std::mutex m;
	return m;
}

inline std::string Dir()
{
	const char* d = std::getenv("BOTORIGIN_HOOK_DIR");
	return d && *d ? d : "botorigin_hooks";
}

inline std::string Path(const char* name) { return Dir() + "/" + name; }

inline bool IsWorld()
{
	return std::strstr(program_invocation_short_name, "world") != nullptr;
}

// reads the file; false = missing or scoped to the other process type. `body` = content without the scope line.
inline bool ReadLocked(const char* name, std::string& body)
{
	std::ifstream f(Path(name));
	if (!f) {
		return false;
	}

	std::stringstream ss;
	ss << f.rdbuf();
	body = ss.str();

	if (body.rfind("@", 0) == 0) {
		const auto nl    = body.find('\n');
		const auto scope = body.substr(1, nl == std::string::npos ? std::string::npos : nl - 1);
		const bool mine  = (scope.rfind("world", 0) == 0) == IsWorld();
		if (!mine) {
			return false;
		}
		body = nl == std::string::npos ? "" : body.substr(nl + 1);
	}

	return true;
}

inline std::string Trim(const std::string& s)
{
	const auto b = s.find_first_not_of(" \t\r\n");
	if (b == std::string::npos) {
		return "";
	}
	return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

inline void WriteLocked(const char* name, const std::string& body)
{
	std::string scoped;
	{
		std::ifstream f(Path(name));
		std::string first;
		if (f && std::getline(f, first) && first.rfind("@", 0) == 0) {
			scoped = first + "\n";
		}
	}

	std::ofstream(Path(name), std::ios::trunc) << scoped << body;
}

inline bool Armed(const char* name)
{
	std::lock_guard<std::mutex> l(Mutex());
	std::string body;
	return ReadLocked(name, body);
}

inline std::string Text(const char* name)
{
	std::lock_guard<std::mutex> l(Mutex());
	std::string body;
	return ReadLocked(name, body) ? Trim(body) : "";
}

inline int Int(const char* name, int def)
{
	const auto t = Text(name);
	if (t.empty()) {
		return def;
	}
	char* end = nullptr;
	const long v = std::strtol(t.c_str(), &end, 10);
	return end && end != t.c_str() ? static_cast<int>(v) : def;
}

// one-shot integer: the value, file removed (0 = not armed)
inline int TakeInt(const char* name)
{
	const int v = Int(name, 0);
	if (v) {
		std::lock_guard<std::mutex> l(Mutex());
		std::remove(Path(name).c_str());
		LogInfo("BOTORIGIN_HOOK [{}] fired with {}", name, v);
	}
	return v;
}

inline bool Take(const char* name)
{
	std::lock_guard<std::mutex> l(Mutex());
	std::string body;
	if (!ReadLocked(name, body)) {
		return false;
	}

	body = Trim(body);
	if (body == "*") {
		LogInfo("BOTORIGIN_HOOK [{}] fired (persistent)", name);
		return true;
	}

	long n = body.empty() ? 1 : std::strtol(body.c_str(), nullptr, 10);
	if (n <= 0) {
		return false;
	}

	n--;
	if (n == 0) {
		std::remove(Path(name).c_str());
	} else {
		WriteLocked(name, std::to_string(n));
	}

	LogInfo("BOTORIGIN_HOOK [{}] fired ({} left)", name, n);
	return true;
}

inline std::string Next(const char* name)
{
	std::lock_guard<std::mutex> l(Mutex());
	std::string body;
	if (!ReadLocked(name, body)) {
		return "";
	}

	std::istringstream in(body);
	std::string first, rest, t;
	in >> first;
	while (in >> t) {
		rest += t + " ";
	}

	if (rest.empty()) {
		std::remove(Path(name).c_str());
	} else {
		WriteLocked(name, rest);
	}

	if (!first.empty()) {
		LogInfo("BOTORIGIN_HOOK [{}] token [{}] (left: [{}])", name, first, Trim(rest));
	}

	return first;
}

// DB fault injection: called by DBcore::QueryDatabase for every query (cheap: one stat when the file is absent)
inline bool DbFail(const char* query)
{
	struct stat st;
	if (::stat(Path("dbfail").c_str(), &st) != 0) {
		return false;
	}

	std::lock_guard<std::mutex> l(Mutex());
	std::string body;
	if (!ReadLocked("dbfail", body)) {
		return false;
	}

	std::istringstream in(body);
	std::vector<std::string> lines;
	std::string line;
	bool hit = false;
	std::string pattern;
	while (std::getline(in, line)) {
		line = Trim(line);
		if (line.empty()) {
			continue;
		}

		const auto sp = line.find(' ');
		if (sp == std::string::npos) {
			lines.push_back(line);
			continue;
		}

		const auto count = line.substr(0, sp);
		const auto pat   = Trim(line.substr(sp + 1));
		if (!hit && !pat.empty() && std::strstr(query, pat.c_str())) {
			hit     = true;
			pattern = pat;
			if (count == "*") {
				lines.push_back(line);
			} else {
				const long n = std::strtol(count.c_str(), nullptr, 10) - 1;
				if (n > 0) {
					lines.push_back(std::to_string(n) + " " + pat);
				}
			}
			continue;
		}

		lines.push_back(line);
	}

	if (!hit) {
		return false;
	}

	std::string out;
	for (const auto& l2 : lines) {
		out += l2 + "\n";
	}
	if (out.empty()) {
		std::remove(Path("dbfail").c_str());
	} else {
		WriteLocked("dbfail", out);
	}

	LogInfo("BOTORIGIN_HOOK [dbfail] injected error 1146 for pattern [{}] into query [{}]", pattern, std::string(query).substr(0, 300));
	return true;
}

// The answer of one zone-entry claim attempt: held (claim_hold) = Refused without SQL; else the next token of
// claim_script: R = Refused, U = Unavailable (both without SQL), anything else / no script = the real claim.
template <class Status, class Fn>
Status ClaimStatus(bool held, Fn real)
{
	if (held) {
		LogInfo("BOTORIGIN_HOOK [claim_hold] claim answered Refused without SQL (held)");
		return Status::Refused;
	}

	const auto t = Next("claim_script");
	if (t == "R") {
		return Status::Refused;
	}
	if (t == "U") {
		return Status::Unavailable;
	}

	return real();
}

// A failing query on ANOTHER thread while a save is running (finding D8): it must not count for the saving thread.
template <class DB>
void ForeignThreadFailure(const char* name, DB& db)
{
	if (!Take(name)) {
		return;
	}

	bool ok = true;
	std::thread t([&db, &ok] { ok = db.QueryDatabase(std::string("SELECT * FROM `botorigin_hook_missing_table`")).Success(); });
	t.join();
	LogInfo("BOTORIGIN_HOOK [{}] a query of another thread failed during this save (success {})", name, ok);
}

// Explicit queries over both aliases of the shared connection (database / content_db) from the main loop of world and
// zone: hook file content_probe (one firing per process that sees it; Take counts, e.g. "4" for world + 3 zones).
template <class DB, class CDB>
void ContentProbe(DB& db, CDB& content)
{
	static auto next = std::chrono::steady_clock::now();
	if (std::chrono::steady_clock::now() < next) {
		return;
	}
	next = std::chrono::steady_clock::now() + std::chrono::seconds(1);

	if (!Take("content_probe")) {
		return;
	}

	auto one = [](auto& d, const char* q) {
		auto r = d.QueryDatabase(std::string(q));
		std::string v = r.Success() && r.RowCount() && r.begin()[0] ? r.begin()[0] : "-";
		return fmt::format("[{}] ok {} err {} value {}", q, r.Success(), r.ErrorNumber(), v);
	};

	LogInfo("BOTORIGIN_HOOK content_probe {} pid {}: content_db status {} {} | {} | database status {} {} | {} | content_db {}",
		program_invocation_short_name, getpid(),
		static_cast<int>(content.GetStatus()), one(content, "SELECT COUNT(*) FROM `npc_types`"), one(content, "SELECT `short_name` FROM `zone` WHERE `zoneidnumber` = 202"),
		static_cast<int>(db.GetStatus()), one(db, "SELECT COUNT(*) FROM `character_data`"), one(db, "SELECT CONNECTION_ID()"),
		one(content, "SELECT CONNECTION_ID()"));
}

// Client objects whose zone entry is held after a successful claim (hook entry_hold_after_claim): no packet is handled,
// the profile is never loaded, so the object can be dropped "claimed but not loaded" (finding E1).
inline std::set<const void*>& HeldEntries()
{
	static std::set<const void*> s;
	return s;
}

}

#define BOTORIGIN_HOOK(...) __VA_ARGS__

#else

#define BOTORIGIN_HOOK(...)

#endif
