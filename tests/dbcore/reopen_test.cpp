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
		MYSQL* before = victim.mysql;
		killer.QueryDatabase("KILL " + id);

		// retry off: the query fails with the lost connection and the status becomes Error; the NEXT query reopens
		auto lost = victim.QueryDatabase(std::string("SELECT 1"), false);
		CHECK(!lost.Success());
		CHECK(victim.GetStatus() == DBcore::Error);

		auto again = victim.QueryDatabase(std::string("SELECT 2"), false);          // Open() -> fresh handle -> works
		CHECK(again.Success() && std::string(again.begin()[0]) == "2");
		CHECK(victim.GetStatus() == DBcore::Connected);
		CHECK(victim.mysql != nullptr);
		CHECK(!__asan_address_is_poisoned(victim.mysql));                // not freed memory
		CHECK(victim.mysql != before);                                   // the old handle was closed, not reused
		CHECK(my_id() != id);                                            // really a new server-side connection
	}

	// a shared (non-owner) handle is never closed by a reconnect of its user
	TestDb owner, user;
	owner.Connect(argv[1], argv[3], argv[4], argv[5], std::atoi(argv[2]));
	user.SetMySQL(owner);
	user.pStatus = DBcore::Error;
	MYSQL* shared = owner.mysql;
	user.Open((uint32*) nullptr, (char*) nullptr);
	CHECK(owner.mysql == shared && !__asan_address_is_poisoned(owner.mysql) && owner.mysqlOwner);

	std::printf("%d failure(s)\n%s\n", failures, failures ? "DBCORE REOPEN FAILED" : "DBCORE REOPEN OK");
	return failures ? 1 : 0;
}
