// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#ifndef MUMBLE_SERVER_DATABASE_DBBAN_H_
#define MUMBLE_SERVER_DATABASE_DBBAN_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <ipxx/Address.hpp>
#include <ipxx/Subnet.hpp>

namespace mumble {
namespace server {
	namespace db {

		/**
		 * A small struct representing what the database needs to know / knows about a ban
		 */
		struct DBBan {
			unsigned int serverID                                          = {};
			ipxx::Subnet subnet                                            = {};
			std::optional< std::string > bannedUserCertHash                = {};
			std::optional< std::string > bannedUserName                    = {};
			std::optional< std::string > reason                            = {};
			std::chrono::time_point< std::chrono::system_clock > startDate = {};
			std::chrono::seconds duration                                  = {};

			DBBan() = default;
			DBBan(unsigned int serverID);

			void setIP(ipxx::Address address, std::uint8_t prefix);
			void setCertHash(std::string &certHash);

			static std::string ipv6ToString(ipxx::Address::ViewConst address);
			static ipxx::Address::V6 ipv6FromString(const std::string &str);

			static constexpr std::uint8_t v4StoredOffset = 96;

			/** The address and prefix as the database stores them. */
			static std::pair< std::string, std::uint8_t > toStored(const ipxx::Subnet &subnet);
			/** A subnet from the database form. A zero address with a cert hash is null. */
			static ipxx::Subnet fromStored(const std::string &baseAddress, std::uint8_t prefixLength, bool hasCert);

			friend bool operator==(const DBBan &lhs, const DBBan &rhs);
			friend bool operator!=(const DBBan &lhs, const DBBan &rhs);
		};

	} // namespace db
} // namespace server
} // namespace mumble

#endif // MUMBLE_SERVER_DATABASE_DBBAN_H_
