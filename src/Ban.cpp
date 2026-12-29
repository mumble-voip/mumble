// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#include "Ban.h"

bool Ban::isExpired() const {
	return (iDuration > 0) && static_cast< int >(iDuration - qdtStart.secsTo(QDateTime::currentDateTime().toUTC())) < 0;
}

bool Ban::operator<(const Ban &other) const {
	// Compare username primarily and address secondarily
	const int unameDifference = qsUsername.localeAwareCompare(other.qsUsername);
	if (unameDifference == 0)
		return subnet < other.subnet;
	else
		return unameDifference < 0;
}

bool Ban::operator==(const Ban &other) const {
	return (subnet == other.subnet) && (qsUsername == other.qsUsername) && (qsHash == other.qsHash)
		   && (qsReason == other.qsReason) && (qdtStart == other.qdtStart) && (iDuration == other.iDuration);
}

bool Ban::hasValidIP() const {
	// 0.0.0.0 is a valid v4 subnet base. Only the all-zero IPv6 address is absent.
	return !subnet.isNull() && !(subnet.address().isV6() && subnet.address().isWildcard());
}

bool Ban::isValid() const {
	return hasValidIP() || !qsHash.isEmpty();
}

QString Ban::toString() const {
	return QString(QLatin1String("Hash: \"%1\", Subnet: \"%2\", Username: \"%3\", Reason: \"%4\", "
								 "BanStart: \"%5\", BanEnd: \"%6\" %7"))
		.arg(qsHash, QString::fromStdString(subnet.text()), qsUsername, qsReason,
			 qdtStart.toLocalTime().toString(QLatin1String("yyyy-MM-dd hh:mm:ss")),
			 qdtStart.toLocalTime().addSecs(iDuration).toString(QLatin1String("yyyy-MM-dd hh:mm:ss")),
			 iDuration == 0 ? QLatin1String("(permanent)") : QLatin1String("(temporary)"));
}

QString Ban::toKey() const {
	// Used for de-duplication
	return qsHash + "\n" + QString::fromStdString(subnet.text());
}

std::size_t qHash(const Ban &b) {
	return std::hash< Ban >{}(b);
}
