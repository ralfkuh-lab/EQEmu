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

#include "common/mysql_request_result.h"
#include "common/types.h"

#include "mysql.h"
#include <cstdint>
#include <memory>
#include <mutex>

#define CR_SERVER_GONE_ERROR    2006
#define CR_SERVER_LOST          2013

namespace mysql { class PreparedStmt; }

// nS-botorigin2: did any query of the calling thread fail between construction and Failed()? Lets a save give its
// void/repository-based parts a result of their own (other threads' failures never count).
class DBErrorProbe {
public:
	DBErrorProbe();
	bool Failed() const;
private:
	uint64_t m_start;
};

class DBcore
{
public:
	enum eStatus {
		Closed, Connected, Error
	};

	using Mutex = std::recursive_mutex;

	DBcore();
	~DBcore();
	eStatus GetStatus() { return m_link->status; }
	// every query that finally failed in this process (all DBcore instances); a save compares it before/after to know
	// that nothing in it failed, including the void wrappers (nS-botorigin2)
	// DIAGNOSTICS ONLY (log lines); never a release authority — it mixes in every thread's failures
	static uint64_t FailedQueryCount();
	// failed queries of the CALLING thread only
	static uint64_t ThreadFailedQueryCount();
	MySQLRequestResult QueryDatabase(const char *query, uint32 querylen, bool retryOnFailureOnce = true);
	MySQLRequestResult QueryDatabase(const std::string& query, bool retryOnFailureOnce = true);
	MySQLRequestResult QueryDatabaseMulti(const std::string &query);
	void TransactionBegin();
	MySQLRequestResult TransactionCommit();
	void TransactionRollback();
	std::string Escape(const std::string& s);
	uint32 DoEscapeString(char *tobuf, const char *frombuf, uint32 fromlen);
	void ping();

	const std::string& GetOriginHost() const;
	void SetOriginHost(const std::string& origin_host);

	bool DoesTableExist(const std::string& table_name);

	// Share o's connection: handle, status, credentials AND mutex travel together in one reference-counted Link. A reconnect by
	// either side (the owner or a borrower that found the error) replaces the handle inside the Link, so every sharer always uses the
	// current handle; the handle is closed when the last sharer is gone, in any destruction order.
	void SetMySQL(const DBcore& o)
	{
		m_link  = o.m_link;
		m_mutex = o.m_mutex;
	}
	void SetMutex(const std::shared_ptr<Mutex>& mutex);

	// only safe on connections shared with other threads if results buffered
	// unsafe to use off main thread due to internal server logging
	// throws std::runtime_error on failure
	mysql::PreparedStmt Prepare(std::string query);

protected:
	bool Open(
		const char *iHost,
		const char *iUser,
		const char *iPassword,
		const char *iDatabase,
		uint32 iPort,
		uint32 *errnum = 0,
		char *errbuf = 0,
		bool iCompress = false,
		bool iSSL = false
	);

private:
	bool Open(uint32 *errnum = nullptr, char *errbuf = nullptr);

	struct Link {
		MYSQL*  mysql = nullptr;
		eStatus status = Closed;
		std::string host;
		std::string user;
		std::string password;
		std::string database;
		bool   compress = false;
		uint32 port = 0;
		bool   ssl = false;

		Link() : mysql(mysql_init(nullptr)) {}
		Link(const Link&) = delete;
		Link& operator=(const Link&) = delete;
		~Link() { if (mysql) { mysql_close(mysql); } }
	};

	std::shared_ptr<Link> m_link = std::make_shared<Link>();

	std::shared_ptr<Mutex> m_mutex;

	std::string origin_host;

	// allows multiple queries to be executed within the same query
	// do not use this under normal operation
	// we use this during database migrations only currently
	void SetMultiStatementsOn()
	{
		mysql_set_server_option(m_link->mysql, MYSQL_OPTION_MULTI_STATEMENTS_ON);
	}

	// disables multiple statements to be executed in one query
	void SetMultiStatementsOff()
	{
		mysql_set_server_option(m_link->mysql, MYSQL_OPTION_MULTI_STATEMENTS_OFF);
	}
};
