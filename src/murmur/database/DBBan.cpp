// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#include "DBBan.h"
#include "ChronoUtils.h"

#include <boost/algorithm/hex.hpp>

#include <cassert>

namespace mumble {
namespace server {
	namespace db {

		DBBan::DBBan(unsigned int serverID) : serverID(serverID) {}

		void DBBan::setIP(ipxx::Address address, std::uint8_t prefix) { subnet.set(address, prefix); }

		void DBBan::setCertHash(std::string &certHash) { bannedUserCertHash = certHash; }

		std::string DBBan::ipv6ToString(const ipxx::Address::ViewConst address) {
			if (address.empty()) {
				return {};
			}

			std::string str;
			// Each byte will be represented by 2 hexadecimal digits and every two bytes, there will be a separator
			// (":")
			str.resize(2 * address.size() + (address.size() / 2 - 1));
			auto inIt  = address.begin();
			auto outIt = str.begin();

			while (inIt != address.end()) {
				outIt = boost::algorithm::hex_lower(inIt, inIt + 1, outIt);
				inIt++;
				outIt = boost::algorithm::hex_lower(inIt, inIt + 1, outIt);
				inIt++;
				if (inIt != address.end()) {
					*outIt = ':';
					outIt++;
				}
			}

			return str;
		}

		ipxx::Address::V6 DBBan::ipv6FromString(const std::string &str) {
			// Each of the 16 bytes is represented by 2 hexadecimal digits and after every 2 bytes (4 digits) there is a
			// colon acting as a separator
			if (str.size() != 16 * 2 + 7) {
				throw boost::algorithm::hex_decode_error();
			}

			ipxx::Address::V6 address;
			auto outIt = address.begin();
			auto inIt  = str.begin();

			while (outIt != address.end()) {
				outIt = boost::algorithm::unhex(inIt, inIt + 2, outIt);
				inIt += 2;
				outIt = boost::algorithm::unhex(inIt, inIt + 2, outIt);
				inIt += 2;
				assert(outIt == address.end() || *inIt == ':');
				inIt++;
			}

			return address;
		}

		std::pair< std::string, std::uint8_t > DBBan::toStored(const ipxx::Subnet &subnet) {
			if (subnet.isNull()) {
				return { ipv6ToString(ipxx::Address::anyV6().v6()), 0 };
			}

			const auto prefix = subnet.address().isV4() ? static_cast< std::uint8_t >(subnet.prefix() + v4StoredOffset)
														: subnet.prefix();

			return { ipv6ToString(subnet.address().v6()), prefix };
		}

		ipxx::Subnet DBBan::fromStored(const std::string &baseAddress, const std::uint8_t prefixLength,
									   const bool hasCert) {
			if (baseAddress.empty()) {
				return {};
			}

			const ipxx::Address address(ipv6FromString(baseAddress));
			// The legacy absent-address sentinel is the all-zero IPv6 address.
			// A mapped 0.0.0.0 is a real v4 subnet base and must be kept.
			if (hasCert && address.isV6() && address.isWildcard()) {
				return {};
			}

			const auto prefix = (address.isV4() && prefixLength > 32)
									? static_cast< std::uint8_t >(prefixLength - v4StoredOffset)
									: prefixLength;

			ipxx::Subnet subnet;
			subnet.set(address, prefix);
			return subnet;
		}

		bool operator==(const DBBan &lhs, const DBBan &rhs) {
			return lhs.serverID == rhs.serverID && lhs.subnet == rhs.subnet && lhs.bannedUserName == rhs.bannedUserName
				   && lhs.bannedUserCertHash == rhs.bannedUserCertHash && lhs.reason == rhs.reason
				   && toEpochSeconds(lhs.startDate) == toEpochSeconds(rhs.startDate) && lhs.duration == rhs.duration;
		}

		bool operator!=(const DBBan &lhs, const DBBan &rhs) { return !(lhs == rhs); }

	} // namespace db
} // namespace server
} // namespace mumble
