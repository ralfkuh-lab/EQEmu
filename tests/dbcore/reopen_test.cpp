// dbcore-reopen: DBcore::Open() after a lost connection must take a FRESH MYSQL handle. The old code did mysql_close(mysql);
// mysql_init(mysql) on the same pointer = a write into freed memory and a connection that lives on a freed block. Proof under
// AddressSanitizer: after the forced connection loss and the reconnect the handle must not be poisoned (freed) memory and must
// not be the old pointer. Build/run: tests/dbcore/run_reopen.sh host port user password schema   (scratch MariaDB, never live).
#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#define private public       // white-box: the handle, the status and Open() are private
#define protected public
#include "common/dbcore.h"
#include "common/database.h"
#include "common/mysql_stmt.h"
#undef private
#undef protected

#include <sanitizer/asan_interface.h>
#include <cstdio>
#include <cstdlib>
#include <string>

using TestDb = Database;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char** argv)
{
	if (argc < 6) { std::printf("usage: host port user pw schema\n"); return 2; }
	TestDb victim, killer;
	if (!victim.Connect(argv[1], argv[3], argv[4], argv[5], std::atoi(argv[2])) || !killer.Connect(argv[1], argv[3], argv[4], argv[5], std::atoi(argv[2]))) { std::printf("connect failed\n"); return 2; }

	auto my_id = [&]() { auto r = victim.QueryDatabase("SELECT CONNECTION_ID()"); return std::string(r.begin()[0]); };

	for (int round = 0; round < 25; round++) {
		const std::string id = my_id();
		MYSQL* before = victim.m_link->mysql;
		killer.QueryDatabase("KILL " + id);

		// retry off: the query fails with the lost connection and the status becomes Error; the NEXT query reopens
		auto lost = victim.QueryDatabase(std::string("SELECT 1"), false);
		CHECK(!lost.Success());
		CHECK(victim.GetStatus() == DBcore::Error);

		auto again = victim.QueryDatabase(std::string("SELECT 2"), false);          // Open() -> fresh handle -> works
		CHECK(again.Success() && std::string(again.begin()[0]) == "2");
		CHECK(victim.GetStatus() == DBcore::Connected);
		CHECK(victim.m_link->mysql != nullptr);
		CHECK(!__asan_address_is_poisoned(victim.m_link->mysql));                // not freed memory
		CHECK(victim.m_link->mysql != before);                                   // the old handle was closed, not reused
		CHECK(my_id() != id);                                            // really a new server-side connection
	}

	// ---- shared connections (SetMySQL: content_db in world/zone): handle, status and mutex stay together ----------------------------------
	auto cur = [](Database& d) { return d.m_link->mysql; };
	auto read_ok = [](Database& d, const char* q) { auto r = d.QueryDatabase(std::string(q), false); return r.Success() && r.RowCount() == 1; };
	auto lose = [&](Database& d) {   // kill the server side of the shared connection (found through whoever asks)
		auto r = d.QueryDatabase(std::string("SELECT CONNECTION_ID()"));
		killer.QueryDatabase("KILL " + std::string(r.begin()[0]));
	};
	{
		// the OWNER finds the loss and reconnects; the borrower must follow to the current handle (the old one is freed)
		auto owner = std::make_unique<Database>();
		auto user  = std::make_unique<Database>();
		owner->Connect(argv[1], argv[3], argv[4], argv[5], std::atoi(argv[2]));
		user->SetMySQL(*owner);
		CHECK(owner->m_link == user->m_link && owner->m_mutex == user->m_mutex);        // one Link, one mutex
		for (int round = 0; round < 10; round++) {
			MYSQL* old = cur(*owner);
			lose(*owner);
			CHECK(!owner->QueryDatabase(std::string("SELECT 1"), false).Success());       // owner discovers the loss
			CHECK(read_ok(*owner, "SELECT 1"));                                            // owner reconnects
			CHECK(cur(*user) == cur(*owner) && cur(*user) != old);                         // the borrower sees the NEW handle
			CHECK(!__asan_address_is_poisoned(cur(*user)));
			CHECK(read_ok(*user, "SELECT 2") && read_ok(*owner, "SELECT 3") && read_ok(*user, "SELECT 4"));   // alternate
		}
		// the BORROWER finds the loss first and reconnects through the shared link (it has no credentials of its own)
		for (int round = 0; round < 10; round++) {
			MYSQL* old = cur(*owner);
			lose(*user);
			CHECK(!user->QueryDatabase(std::string("SELECT 1"), false).Success());
			CHECK(read_ok(*user, "SELECT 1"));                                             // reconnect by the borrower
			CHECK(cur(*owner) == cur(*user) && cur(*owner) != old && !__asan_address_is_poisoned(cur(*owner)));
			CHECK(read_ok(*owner, "SELECT 2") && read_ok(*user, "SELECT 3"));
		}
		// a prepared statement dies with its connection: destroying it after the reconnect must not touch freed memory
		{
			auto stmt = std::make_unique<mysql::PreparedStmt>(owner->Prepare("SELECT 1"));
			lose(*owner);
			owner->QueryDatabase(std::string("SELECT 1"), false);
			CHECK(read_ok(*user, "SELECT 1"));
			stmt.reset();
		}
		user.reset();                                                                       // borrower first ...
		CHECK(read_ok(*owner, "SELECT 5"));
		owner.reset();
	}
	{   // ... and the owner first: the borrower keeps the connection alive, then closes it
		auto owner = std::make_unique<Database>();
		auto user  = std::make_unique<Database>();
		owner->Connect(argv[1], argv[3], argv[4], argv[5], std::atoi(argv[2]));
		user->SetMySQL(*owner);
		owner.reset();
		CHECK(read_ok(*user, "SELECT 6"));
		lose(*user);
		user->QueryDatabase(std::string("SELECT 1"), false);
		CHECK(read_ok(*user, "SELECT 7"));
		user.reset();
	}

	std::printf("%d failure(s)\n%s\n", failures, failures ? "DBCORE REOPEN FAILED" : "DBCORE REOPEN OK");
	return failures ? 1 : 0;
}
