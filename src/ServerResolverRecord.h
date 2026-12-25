// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#ifndef MUMBLE_MUMBLE_SERVERRESOLVERRECORD_H_
#define MUMBLE_MUMBLE_SERVERRESOLVERRECORD_H_

#include <ipxx/Address.hpp>

#include <QtCore/QList>
#include <QtCore/QString>

class ServerResolverRecord {
public:
	ServerResolverRecord();
	ServerResolverRecord(QString hostname_, quint16 port_, qint64 priority_, QList< ipxx::Address > addresses_);

	QString hostname();
	quint16 port();
	qint64 priority();
	QList< ipxx::Address > addresses();

protected:
	QString m_hostname;
	quint16 m_port;
	qint64 m_priority;
	QList< ipxx::Address > m_addresses;
};

#endif
