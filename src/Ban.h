// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#ifndef MUMBLE_BAN_H_
#define MUMBLE_BAN_H_

#include <ipxx/Subnet.hpp>

#include <QtCore/QDateTime>
#include <QtCore/QString>
#include <QtCore/QtGlobal>

struct Ban {
	ipxx::Subnet subnet;
	QString qsUsername;
	QString qsHash;
	QString qsReason;
	QDateTime qdtStart;
	unsigned int iDuration;
	bool isExpired() const;
	bool hasValidIP() const;
	bool isValid() const;
	bool operator<(const Ban &) const;
	bool operator==(const Ban &) const;
	QString toString() const;
	QString toKey() const;
};

namespace std {
template<> struct hash< Ban > {
	std::size_t operator()(const Ban &ban) const {
		return qHash(ban.qsHash) ^ std::hash< ipxx::Subnet >{}(ban.subnet) ^ qHash(ban.qsUsername);
	}
};
} // namespace std

std::size_t qHash(const Ban &);

#endif
