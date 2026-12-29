// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#include "MumbleServerIce.h"

#include "Ban.h"
#include "Channel.h"
#include "ChannelListenerManager.h"
#include "DBState.h"
#include "Group.h"
#include "Meta.h"
#include "MumbleServer.h"
#include "QtUtils.h"
#include "Server.h"
#include "ServerUser.h"
#include "ServerUserInfo.h"
#include "User.h"
#include "Utils.h"

#include "murmur/database/ChronoUtils.h"
#include "murmur/database/UserProperty.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QSettings>
#include <QtCore/QStack>

#include <openssl/err.h>

#include <Ice/Ice.h>
#include <Ice/SliceChecksums.h>
#include <IceUtil/IceUtil.h>

#include <cassert>
#include <chrono>
#include <limits>
#include <sstream>
#include <unordered_set>

using namespace std;
using namespace MumbleServer;

static MumbleServerIce *mi = nullptr;
static Ice::ObjectPtr iopServer;
static Ice::PropertiesPtr ippProperties;

void IceParse(int &argc, char *argv[]) {
	ippProperties = Ice::createProperties(argc, argv);
}

void IceStart() {
	mi = new MumbleServerIce();
}

void IceStop() {
	delete mi;
	mi = nullptr;
}

/// Remove all NUL bytes from |s|.
static std::string iceRemoveNul(std::string s) {
	std::vector< char > newstr;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s.at(i);
		if (c == 0) {
			continue;
		}
		newstr.push_back(s.at(i));
	}
	return std::string(newstr.begin(), newstr.end());
}

/// Marshall the QString |s| to be safe for use on
/// the wire in Ice messages, parameters
/// and return values.
///
/// What happens under the hood is that the string
/// is converted to UTF-8, and all NUL bytes are
/// removed.
static std::string iceString(const std::string &s) {
	return iceRemoveNul(s);
}
static std::string iceString(const QString &s) {
	return iceRemoveNul(u8(s));
}

/// Convert the bytes in std::string to base64 using the
/// base64 alphabet from RFC 2045.
///
/// The size of the string may not exceed sizeof(int).
/// If the function is passed a string bigger than that,
/// it will return an empty string.
static std::string iceBase64(const std::string &s) {
	if (s.size() > static_cast< size_t >(std::numeric_limits< int >::max())) {
		return std::string();
	}

	QByteArray ba(s.data(), static_cast< int >(s.size()));
	QByteArray ba64 = ba.toBase64();

	return std::string(ba64.data(), static_cast< size_t >(ba64.size()));
}

static void logToLog(const ::mumble::server::db::DBLogEntry &entry, ::MumbleServer::LogEntry &le) {
	le.timestamp = static_cast< Ice::Int >(mumble::server::db::toEpochSeconds(entry.timestamp));
	le.txt       = iceString(entry.message);
}

static void userToUser(const ::User *p, ::MumbleServer::User &mp) {
	mp.session         = static_cast< int >(p->uiSession);
	mp.userid          = p->iId;
	mp.name            = iceString(p->qsName);
	mp.mute            = p->bMute;
	mp.deaf            = p->bDeaf;
	mp.suppress        = p->bSuppress;
	mp.recording       = p->bRecording;
	mp.prioritySpeaker = p->bPrioritySpeaker;
	mp.selfMute        = p->bSelfMute;
	mp.selfDeaf        = p->bSelfDeaf;
	mp.channel         = static_cast< int >(p->cChannel->iId);
	mp.comment         = iceString(p->qsComment);

	const ServerUser *u = static_cast< const ServerUser * >(p);
	mp.onlinesecs       = u->bwr.onlineSeconds();
	mp.bytespersec      = u->bwr.bandwidth();
	mp.version2         = static_cast< long >(u->m_version);
	mp.version          = static_cast< int >(Version::toLegacyVersion(u->m_version));
	mp.release          = iceString(u->qsRelease);
	mp.os               = iceString(u->qsOS);
	mp.osversion        = iceString(u->qsOSVersion);
	mp.identity         = iceString(u->qsIdentity);
	mp.context          = iceBase64(u->ssContext);
	mp.idlesecs         = u->bwr.idleSeconds();
	mp.udpPing          = u->dUDPPingAvg;
	mp.tcpPing          = u->dTCPPingAvg;

	mp.tcponly = u->aiUdpFlag.loadRelaxed() == 0;

	::MumbleServer::NetAddress addr(16, 0);
	const auto bytes = u->tcpAddress().v6();
	for (unsigned int i = 0; i < 16; ++i) {
		addr[i] = bytes[i];
	}

	mp.address = addr;
}

static void channelToChannel(const ::Channel *c, ::MumbleServer::Channel &mc) {
	mc.id          = static_cast< int >(c->iId);
	mc.name        = iceString(c->qsName);
	mc.parent      = c->cParent ? static_cast< int >(c->cParent->iId) : -1;
	mc.description = iceString(c->qsDesc);
	mc.position    = c->iPosition;
	mc.links.clear();
	for (::Channel *chn : c->qsPermLinks) {
		mc.links.push_back(static_cast< int >(chn->iId));
	}
	mc.temporary = c->bTemporary;
}

static void ACLtoACL(const ::ChanACL *acl, ::MumbleServer::ACL &ma) {
	ma.applyHere = acl->bApplyHere;
	ma.applySubs = acl->bApplySubs;
	ma.inherited = false;
	ma.userid    = acl->iUserId;
	ma.group     = iceString(acl->qsGroup);
	ma.allow     = static_cast< int >(acl->pAllow);
	ma.deny      = static_cast< int >(acl->pDeny);
}

static void groupToGroup(const ::Group *g, ::MumbleServer::Group &mg) {
	mg.name        = iceString(g->qsName);
	mg.inherit     = g->bInherit;
	mg.inheritable = g->bInheritable;
	mg.add.clear();
	mg.remove.clear();
	mg.members.clear();
}

static void banToBan(const ::Ban &b, ::MumbleServer::Ban &mb) {
	::MumbleServer::NetAddress addr(16, 0);
	if (!b.subnet.isNull()) {
		const auto address = b.subnet.address();
		const auto bytes   = address.v6();
		for (std::uint8_t i = 0; i < 16; ++i) {
			addr[i] = bytes[i];
		}
	}

	mb.address  = addr;
	mb.bits     = b.subnet.isNull() ? 0 : (b.subnet.address().isV4() ? b.subnet.prefix() + 96 : b.subnet.prefix());
	mb.name     = iceString(b.qsUsername);
	mb.hash     = iceString(b.qsHash);
	mb.reason   = iceString(b.qsReason);
	mb.start    = static_cast< int >(b.qdtStart.toLocalTime().toSecsSinceEpoch());
	mb.duration = static_cast< int >(b.iDuration);
}

static void banToBan(const ::MumbleServer::Ban &mb, ::Ban &b) {
	// Ice always carries the prefix in the 128-bit form.
	// A mapped IPv4 /n is stored as n + 96, so a /32 arrives as 128 and a /0 as 96.
	// Anything below 96 on a mapped address is not a valid IPv4 prefix.
	// It is the no-IP case (certificate-only) or an invalid combination, and the subnet stays null.
	b.subnet = {};
	if (mb.address.size() == 16 && mb.bits >= 0 && mb.bits <= 128) {
		ipxx::Address::V6 bytes;
		for (std::uint8_t i = 0; i < 16; ++i) {
			bytes[i] = static_cast< std::uint8_t >(mb.address[i]);
		}
		const ipxx::Address address(bytes);
		if (address.isV4()) {
			if (mb.bits >= 96) {
				b.subnet.set(address, static_cast< std::uint8_t >(mb.bits - 96));
			}
		} else if (mb.bits <= 128) {
			b.subnet.set(address, static_cast< std::uint8_t >(mb.bits));
		}
	}

	b.qsUsername = u8(mb.name);
	b.qsHash     = u8(mb.hash);
	b.qsReason   = u8(mb.reason);
	b.qdtStart   = QDateTime::fromSecsSinceEpoch(static_cast< quint32 >(mb.start)).toUTC();
	b.iDuration  = static_cast< unsigned int >(mb.duration);
}

static void infoToInfo(const ::MumbleServer::UserInfoMap &map, ::ServerUserInfo &info) {
	if (map.find(::MumbleServer::UserInfo::UserName) != map.end()) {
		info.qsName = QString::fromStdString(map.at(::MumbleServer::UserInfo::UserName));
	}
	if (map.find(::MumbleServer::UserInfo::UserEmail) != map.end()) {
		info.qslEmail << QString::fromStdString(map.at(::MumbleServer::UserInfo::UserEmail));
	}
	if (map.find(::MumbleServer::UserInfo::UserComment) != map.end()) {
		info.qsComment = QString::fromStdString(map.at(::MumbleServer::UserInfo::UserComment));
	}
	if (map.find(::MumbleServer::UserInfo::UserHash) != map.end()) {
		info.qsHash = QString::fromStdString(map.at(::MumbleServer::UserInfo::UserHash));
	}
	// ::MumbleServer::UserInfo::UserPassword not supported
	// ::MumbleServer::UserInfo::UserLastActive not supported
	// ::MumbleServer::UserInfo::UserKDFIterations not supported
}

static void infoToInfo(const QMap< int, QString > &info, ::MumbleServer::UserInfoMap &im) {
	QMap< int, QString >::const_iterator i;
	for (i = info.constBegin(); i != info.constEnd(); ++i)
		im[static_cast<::MumbleServer::UserInfo >(i.key())] = iceString(i.value());
}

static void infoToInfo(const ::MumbleServer::UserInfoMap &im, QMap< int, QString > &info) {
	::MumbleServer::UserInfoMap::const_iterator i;
	for (i = im.begin(); i != im.end(); ++i)
		info.insert((*i).first, u8((*i).second));
}

static void textmessageToTextmessage(const ::TextMessage &tm, ::MumbleServer::TextMessage &tmdst) {
	tmdst.text = iceString(tm.qsText);

	for (unsigned int i : tm.qlSessions) {
		tmdst.sessions.push_back(static_cast< int >(i));
	}

	for (unsigned int i : tm.qlChannels) {
		tmdst.channels.push_back(static_cast< int >(i));
	}

	for (unsigned int i : tm.qlTrees) {
		tmdst.trees.push_back(static_cast< int >(i));
	}
}

::MumbleServer::DBState dbstateToDBState(::DBState state) {
	switch (state) {
		case ::DBState::Normal:
			return ::MumbleServer::DBState::Normal;
		case ::DBState::ReadOnly:
			return ::MumbleServer::DBState::ReadOnly;
	}

	assert(false);
	return ::MumbleServer::DBState::Normal;
}

::DBState dbstateToDBState(::MumbleServer::DBState state) {
	switch (state) {
		case ::MumbleServer::DBState::Normal:
			return ::DBState::Normal;
		case ::MumbleServer::DBState::ReadOnly:
			return ::DBState::ReadOnly;
	}

	assert(false);
	return ::DBState::Normal;
}

class ServerLocator : public virtual Ice::ServantLocator {
public:
	virtual Ice::ObjectPtr locate(const Ice::Current &, Ice::LocalObjectPtr &);
	virtual void finished(const Ice::Current &, const Ice::ObjectPtr &, const Ice::LocalObjectPtr &){};
	virtual void deactivate(const std::string &){};
};

MumbleServerIce::MumbleServerIce() {
	count = 0;

	if (::Meta::mp->qsIceEndpoint.isEmpty())
		return;

	Ice::PropertiesPtr ipp = Ice::createProperties();

	::Meta::mp->qsSettings->beginGroup("Ice");
	for (const QString &v : ::Meta::mp->qsSettings->childKeys()) {
		ipp->setProperty(iceString(v), iceString(::Meta::mp->qsSettings->value(v).toString()));
	}
	::Meta::mp->qsSettings->endGroup();

	Ice::PropertyDict props = ippProperties->getPropertiesForPrefix("");
	Ice::PropertyDict::iterator i;
	for (i = props.begin(); i != props.end(); ++i) {
		ipp->setProperty((*i).first, (*i).second);
	}
	ipp->setProperty("Ice.ImplicitContext", "Shared");

	Ice::InitializationData idd;
	idd.properties = ipp;

	try {
		communicator = Ice::initialize(idd);
		if (!::Meta::mp->qsIceSecretWrite.isEmpty()) {
			::Ice::ImplicitContextPtr impl = communicator->getImplicitContext();
			if (impl)
				impl->put("secret", iceString(::Meta::mp->qsIceSecretWrite));
		}
		adapter =
			communicator->createObjectAdapterWithEndpoints("Mumble Server", qPrintable(::Meta::mp->qsIceEndpoint));
		MetaPtr m = new MetaI;
#if ICE_INT_VERSION >= 30700
		MetaPrx mprx = MetaPrx::uncheckedCast(adapter->add(m, Ice::stringToIdentity("Meta")));
#else
		MetaPrx mprx = MetaPrx::uncheckedCast(adapter->add(m, communicator->stringToIdentity("Meta")));
#endif
		adapter->addServantLocator(new ServerLocator(), "s");

		iopServer = new ServerI;

		adapter->activate();
		for (const Ice::EndpointPtr &ep : mprx->ice_getEndpoints()) {
			qWarning("MumbleServerIce: Endpoint \"%s\" running", qPrintable(u8(ep->toString())));
		}

		meta->connectListener(this);
	} catch (Ice::Exception &e) {
		std::stringstream stream;
		e.ice_print(stream);
		qCritical("MumbleServerIce: Initialization failed: %s", qPrintable(u8(stream.str())));
	}
}

MumbleServerIce::~MumbleServerIce() {
	if (communicator) {
		communicator->shutdown();
		communicator->waitForShutdown();
		communicator->destroy();
		communicator = nullptr;
		qWarning("MumbleServerIce: Shutdown complete");
	}
	iopServer = nullptr;
}

void MumbleServerIce::customEvent(QEvent *evt) {
	if (evt->type() == EXEC_QEVENT)
		static_cast< ExecEvent * >(evt)->execute();
}

void MumbleServerIce::badMetaProxy(const ::MumbleServer::MetaCallbackPrx &prx) {
	qCritical("Ice MetaCallback %s failed", qPrintable(QString::fromStdString(communicator->proxyToString(prx))));
	removeMetaCallback(prx);
}

void MumbleServerIce::badServerProxy(const ::MumbleServer::ServerCallbackPrx &prx, const ::Server *server) {
	server->log(QString("Ice ServerCallback %1 failed").arg(QString::fromStdString(communicator->proxyToString(prx))));
	removeServerCallback(server, prx);
}

void MumbleServerIce::badAuthenticator(::Server *server) {
	server->disconnectAuthenticator(this);
	const ::MumbleServer::ServerAuthenticatorPrx &prx = qmServerAuthenticator.value(server->iServerNum);
	server->log(QString("Ice Authenticator %1 failed").arg(QString::fromStdString(communicator->proxyToString(prx))));
	removeServerAuthenticator(server);
	removeServerUpdatingAuthenticator(server);
}

void MumbleServerIce::addMetaCallback(const ::MumbleServer::MetaCallbackPrx &prx) {
	if (!qlMetaCallbacks.contains(prx)) {
		qWarning("Added Ice MetaCallback %s", qPrintable(QString::fromStdString(communicator->proxyToString(prx))));
		qlMetaCallbacks.append(prx);
	}
}

void MumbleServerIce::removeMetaCallback(const ::MumbleServer::MetaCallbackPrx &prx) {
	if (qlMetaCallbacks.removeAll(prx)) {
		qWarning("Removed Ice MetaCallback %s", qPrintable(QString::fromStdString(communicator->proxyToString(prx))));
	}
}

void MumbleServerIce::addServerCallback(const ::Server *server, const ::MumbleServer::ServerCallbackPrx &prx) {
	QList<::MumbleServer::ServerCallbackPrx > &cbList = qmServerCallbacks[server->iServerNum];

	if (!cbList.contains(prx)) {
		server->log(
			QString("Added Ice ServerCallback %1").arg(QString::fromStdString(communicator->proxyToString(prx))));
		cbList.append(prx);
	}
}

void MumbleServerIce::removeServerCallback(const ::Server *server, const ::MumbleServer::ServerCallbackPrx &prx) {
	if (qmServerCallbacks[server->iServerNum].removeAll(prx)) {
		server->log(
			QString("Removed Ice ServerCallback %1").arg(QString::fromStdString(communicator->proxyToString(prx))));
	}
}

void MumbleServerIce::removeServerCallbacks(const ::Server *server) {
	if (qmServerCallbacks.contains(server->iServerNum)) {
		server->log(QString("Removed all Ice ServerCallbacks"));
		qmServerCallbacks.remove(server->iServerNum);
	}
}

void MumbleServerIce::addServerContextCallback(const ::Server *server, int session_id, const QString &action,
											   const ::MumbleServer::ServerContextCallbackPrx &prx) {
	QMap< QString, ::MumbleServer::ServerContextCallbackPrx > &callbacks =
		qmServerContextCallbacks[server->iServerNum][session_id];

	if (!callbacks.contains(action) || callbacks[action] != prx) {
		server->log(QString("Added Ice ServerContextCallback %1 for session %2, action %3")
						.arg(QString::fromStdString(communicator->proxyToString(prx)))
						.arg(session_id)
						.arg(action));
		callbacks.insert(action, prx);
	}
}

const QMap< int, QMap< QString, ::MumbleServer::ServerContextCallbackPrx > >
	MumbleServerIce::getServerContextCallbacks(const ::Server *server) const {
	return qmServerContextCallbacks[server->iServerNum];
}

void MumbleServerIce::removeServerContextCallback(const ::Server *server, int session_id, const QString &action) {
	if (qmServerContextCallbacks[server->iServerNum][session_id].remove(action)) {
		server->log(QString("Removed Ice ServerContextCallback for session %1, action %2").arg(session_id).arg(action));
	}
}

void MumbleServerIce::setServerAuthenticator(const ::Server *server,
											 const ::MumbleServer::ServerAuthenticatorPrx &prx) {
	if (prx != qmServerAuthenticator[server->iServerNum]) {
		server->log(
			QString("Set Ice Authenticator to %1").arg(QString::fromStdString(communicator->proxyToString(prx))));
		qmServerAuthenticator[server->iServerNum] = prx;
	}
}

const ::MumbleServer::ServerAuthenticatorPrx MumbleServerIce::getServerAuthenticator(const ::Server *server) const {
	return qmServerAuthenticator[server->iServerNum];
}

void MumbleServerIce::removeServerAuthenticator(const ::Server *server) {
	if (qmServerAuthenticator.remove(server->iServerNum)) {
		server->log(QString("Removed Ice Authenticator %1")
						.arg(QString::fromStdString(communicator->proxyToString(getServerAuthenticator(server)))));
	}
}

void MumbleServerIce::setServerUpdatingAuthenticator(const ::Server *server,
													 const ::MumbleServer::ServerUpdatingAuthenticatorPrx &prx) {
	if (prx != qmServerUpdatingAuthenticator[server->iServerNum]) {
		server->log(QString("Set Ice UpdatingAuthenticator to %1")
						.arg(QString::fromStdString(communicator->proxyToString(prx))));
		qmServerUpdatingAuthenticator[server->iServerNum] = prx;
	}
}

const ::MumbleServer::ServerUpdatingAuthenticatorPrx
	MumbleServerIce::getServerUpdatingAuthenticator(const ::Server *server) const {
	return qmServerUpdatingAuthenticator[server->iServerNum];
}

void MumbleServerIce::removeServerUpdatingAuthenticator(const ::Server *server) {
	if (qmServerUpdatingAuthenticator.contains(server->iServerNum)) {
		server->log(
			QString("Removed Ice UpdatingAuthenticator %1")
				.arg(QString::fromStdString(communicator->proxyToString(getServerUpdatingAuthenticator(server)))));
		qmServerUpdatingAuthenticator.remove(server->iServerNum);
	}
}

/// Calls the given function on every proxy in the list. Proxies for which the call fails are passed to onFailure
/// only after all calls are done, as onFailure is expected to remove them from the list being iterated over.
template< typename Proxy, typename Call, typename OnFailure >
static void callProxies(const QList< Proxy > &proxies, Call call, OnFailure onFailure) {
	QList< Proxy > failedProxies;

	for (const Proxy &prx : proxies) {
		try {
			call(prx);
		} catch (...) {
			failedProxies.append(prx);
		}
	}

	for (const Proxy &prx : failedProxies) {
		onFailure(prx);
	}
}

static ServerPrx idToProxy(unsigned int id, const Ice::ObjectAdapterPtr &adapter) {
	Ice::Identity ident;
	ident.category = "s";
	ident.name     = iceString(QString::number(id));

	return ServerPrx::uncheckedCast(adapter->createProxy(ident));
}

void MumbleServerIce::started(::Server *s) {
	s->connectListener(mi);
	connect(s, SIGNAL(contextAction(const User *, const QString &, unsigned int, int)), this,
			SLOT(contextAction(const User *, const QString &, unsigned int, int)));

	const QList<::MumbleServer::MetaCallbackPrx > &qlList = qlMetaCallbacks;

	if (qlList.isEmpty())
		return;

	callProxies(
		qlList, [&](const ::MumbleServer::MetaCallbackPrx &prx) { prx->started(idToProxy(s->iServerNum, adapter)); },
		[&](const ::MumbleServer::MetaCallbackPrx &prx) { badMetaProxy(prx); });
}

void MumbleServerIce::stopped(::Server *s) {
	removeServerCallbacks(s);
	removeServerAuthenticator(s);
	removeServerUpdatingAuthenticator(s);

	const QList<::MumbleServer::MetaCallbackPrx > &qmList = qlMetaCallbacks;

	if (qmList.isEmpty())
		return;

	callProxies(
		qmList, [&](const ::MumbleServer::MetaCallbackPrx &prx) { prx->stopped(idToProxy(s->iServerNum, adapter)); },
		[&](const ::MumbleServer::MetaCallbackPrx &prx) { badMetaProxy(prx); });
}

void MumbleServerIce::userConnected(const ::User *p) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::User mp;
	userToUser(p, mp);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->userConnected(mp); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::userDisconnected(const ::User *p) {
	::Server *s = qobject_cast<::Server * >(sender());

	qmServerContextCallbacks[s->iServerNum].remove(static_cast< int >(p->uiSession));

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::User mp;
	userToUser(p, mp);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->userDisconnected(mp); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::userStateChanged(const ::User *p) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::User mp;
	userToUser(p, mp);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->userStateChanged(mp); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::userTextMessage(const ::User *p, const ::TextMessage &message) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::User mp;
	userToUser(p, mp);

	::MumbleServer::TextMessage textMessage;
	textmessageToTextmessage(message, textMessage);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->userTextMessage(mp, textMessage); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::channelCreated(const ::Channel *c) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::Channel mc;
	channelToChannel(c, mc);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->channelCreated(mc); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::channelRemoved(const ::Channel *c) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::Channel mc;
	channelToChannel(c, mc);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->channelRemoved(mc); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::channelStateChanged(const ::Channel *c) {
	::Server *s = qobject_cast<::Server * >(sender());

	const QList<::MumbleServer::ServerCallbackPrx > &qmList = qmServerCallbacks[s->iServerNum];

	if (qmList.isEmpty())
		return;

	::MumbleServer::Channel mc;
	channelToChannel(c, mc);

	callProxies(
		qmList, [&](const ::MumbleServer::ServerCallbackPrx &prx) { prx->channelStateChanged(mc); },
		[&](const ::MumbleServer::ServerCallbackPrx &prx) { badServerProxy(prx, s); });
}

void MumbleServerIce::contextAction(const ::User *pSrc, const QString &action, unsigned int session, int iChannel) {
	::Server *s = qobject_cast<::Server * >(sender());

	if (!qmServerContextCallbacks.contains(s->iServerNum))
		return;

	QMap< int, QMap< QString, ::MumbleServer::ServerContextCallbackPrx > > &qmServer =
		qmServerContextCallbacks[s->iServerNum];
	if (!qmServer.contains(static_cast< int >(pSrc->uiSession)))
		return;

	QMap< QString, ::MumbleServer::ServerContextCallbackPrx > &qmUser = qmServer[static_cast< int >(pSrc->uiSession)];
	if (!qmUser.contains(action))
		return;

	const ::MumbleServer::ServerContextCallbackPrx &prx = qmUser[action];

	::MumbleServer::User mp;
	userToUser(pSrc, mp);

	try {
		prx->contextAction(iceString(action), mp, static_cast< int >(session), iChannel);
	} catch (...) {
		s->log(QString("Ice ServerContextCallback %1 for session %2, action %3 failed")
				   .arg(QString::fromStdString(communicator->proxyToString(prx)))
				   .arg(pSrc->uiSession)
				   .arg(action));
		removeServerContextCallback(s, static_cast< int >(pSrc->uiSession), action);

		// Remove clientside entry
		MumbleProto::ContextActionModify mpcam;
		mpcam.set_action(iceString(action));
		mpcam.set_operation(MumbleProto::ContextActionModify_Operation_Remove);
		ServerUser *su = s->qhUsers.value(pSrc->uiSession);
		if (su)
			s->sendMessage(su, mpcam);
	}
}

void MumbleServerIce::idToNameSlot(QString &name, int id) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerAuthenticatorPrx prx = getServerAuthenticator(server);
	try {
		name = u8(prx->idToName(id));
	} catch (...) {
		badAuthenticator(server);
	}
}
void MumbleServerIce::idToTextureSlot(QByteArray &qba, int id) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerAuthenticatorPrx prx = getServerAuthenticator(server);
	try {
		const ::MumbleServer::Texture &tex = prx->idToTexture(id);

		qba.resize(static_cast< int >(tex.size()));
		char *ptr = qba.data();
		for (unsigned int i = 0; i < tex.size(); ++i)
			ptr[i] = static_cast< char >(tex[i]);
	} catch (...) {
		badAuthenticator(server);
	}
}

void MumbleServerIce::nameToIdSlot(int &id, const QString &name) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerAuthenticatorPrx prx = getServerAuthenticator(server);
	try {
		id = prx->nameToId(iceString(name));
	} catch (...) {
		badAuthenticator(server);
	}
}

void MumbleServerIce::authenticateSlot(int &res, QString &uname, int sessionId,
									   const QList< QSslCertificate > &certlist, const QString &certhash,
									   bool certstrong, const QString &pw) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerAuthenticatorPrx prx = getServerAuthenticator(server);
	::std::string newname;
	::MumbleServer::GroupNameList groups;
	::MumbleServer::CertificateList certs;

	certs.resize(static_cast< std::size_t >(certlist.size()));
	for (int i = 0; i < certlist.size(); ++i) {
		::MumbleServer::CertificateDer der;
		QByteArray qba = certlist.at(i).toDer();
		der.resize(static_cast< std::size_t >(qba.size()));
		const char *ptr = qba.constData();
		for (int j = 0; j < qba.size(); ++j)
			der[static_cast< std::size_t >(j)] = static_cast< unsigned char >(ptr[j]);
		certs[static_cast< std::size_t >(i)] = der;
	}

	try {
		res =
			prx->authenticate(iceString(uname), iceString(pw), certs, iceString(certhash), certstrong, newname, groups);
	} catch (...) {
		badAuthenticator(server);
	}
	if (res >= 0) {
		if (newname.length() > 0)
			uname = u8(newname);
		QStringList qsl;
		for (const ::std::string &str : groups) {
			qsl << u8(str);
		}
		if (!qsl.isEmpty())
			server->setTempGroups(res, sessionId, nullptr, qsl);
	}
}

void MumbleServerIce::registerUserSlot(int &res, const QMap< int, QString > &info) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;

	::MumbleServer::UserInfoMap im;

	infoToInfo(info, im);
	try {
		res = prx->registerUser(im);
	} catch (...) {
		badAuthenticator(server);
	}
}

void MumbleServerIce::unregisterUserSlot(int &res, int id) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;
	try {
		res = prx->unregisterUser(id);
	} catch (...) {
		badAuthenticator(server);
	}
}

void MumbleServerIce::getRegistrationSlot(int &res, int id, QMap< int, QString > &info) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;

	::MumbleServer::UserInfoMap im;
	try {
		if (prx->getInfo(id, im)) {
			res = 1;
			infoToInfo(im, info);
		}
	} catch (...) {
		badAuthenticator(server);
		return;
	}
}

void MumbleServerIce::getRegisteredUsersSlot(const QString &filter, QMap< int, QString > &m) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;

	::MumbleServer::NameMap lst;

	try {
		lst = prx->getRegisteredUsers(iceString(filter));
	} catch (...) {
		badAuthenticator(server);
		return;
	}
	::MumbleServer::NameMap::const_iterator i;
	for (i = lst.begin(); i != lst.end(); ++i)
		m.insert((*i).first, u8((*i).second));
}

void MumbleServerIce::setInfoSlot(int &res, int id, const QMap< int, QString > &info) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;

	MumbleServer::UserInfoMap im;
	infoToInfo(info, im);

	try {
		res = prx->setInfo(id, im);
	} catch (...) {
		badAuthenticator(server);
	}
}

void MumbleServerIce::setTextureSlot(int &res, int id, const QByteArray &texture) {
	::Server *server = qobject_cast<::Server * >(sender());

	const ServerUpdatingAuthenticatorPrx prx = getServerUpdatingAuthenticator(server);
	if (!prx)
		return;

	::MumbleServer::Texture tex;
	tex.resize(static_cast< std::size_t >(texture.size()));
	const char *ptr = texture.constData();
	for (unsigned int i = 0; i < static_cast< unsigned int >(texture.size()); ++i)
		tex[i] = static_cast< unsigned char >(ptr[i]);

	try {
		res = prx->setTexture(id, tex);
	} catch (...) {
		badAuthenticator(server);
	}
}

Ice::ObjectPtr ServerLocator::locate(const Ice::Current &, Ice::LocalObjectPtr &) {
	return iopServer;
}

#define FIND_SERVER ::Server *server = meta->qhServers.value(static_cast< unsigned int >(server_id));

#define NEED_SERVER_EXISTS                                                                  \
	FIND_SERVER                                                                             \
	if (!server && !meta->dbWrapper.serverExists(static_cast< unsigned int >(server_id))) { \
		cb->ice_exception(::Ice::ObjectNotExistException(__FILE__, __LINE__));              \
		return;                                                                             \
	}

#define NEED_SERVER                                 \
	FIND_SERVER                                     \
	if (!server) {                                  \
		cb->ice_exception(ServerBootedException()); \
		return;                                     \
	}

#define NEED_PLAYER                                                                 \
	ServerUser *user = server->qhUsers.value(static_cast< unsigned int >(session)); \
	if (!user) {                                                                    \
		cb->ice_exception(::MumbleServer::InvalidSessionException());               \
		return;                                                                     \
	}

#define NEED_CHANNEL_VAR(x, y)                                        \
	x = server->qhChannels.value(static_cast< unsigned int >(y));     \
	if (!x) {                                                         \
		cb->ice_exception(::MumbleServer::InvalidChannelException()); \
		return;                                                       \
	}

#define NEED_CHANNEL    \
	::Channel *channel; \
	NEED_CHANNEL_VAR(channel, channelid);

#define REQUIRE_EXISTING_LISTENER(user, channel)                       \
	if (!server->channelListenerExists(*user, *channel)) {             \
		cb->ice_exception(::MumbleServer::InvalidListenerException()); \
		return;                                                        \
	}

#define VERIFY_DB_NOT_IN_READONLY                      \
	if (meta->assumedDBState == ::DBState::ReadOnly) { \
		cb->ice_exception(ReadOnlyModeException());    \
		return;                                        \
	}

void ServerI::ice_ping(const Ice::Current &current) const {
	// This is executed in the ice thread.
	int server_id = u8(current.id.name).toInt();
	if (!meta->dbWrapper.serverExists(static_cast< unsigned int >(server_id)))
		throw ::Ice::ObjectNotExistException(__FILE__, __LINE__);
}

// These macros wrap the body of the impl_* functions in a try...catch
// block that ensure that any unhandled exceptions that are thrown inside
// these functions will not prevent the asynchronous method dispatch (AMD)
// to get hung up mid-operation as this can lead to deadlocks within the
// Ice code upon an attempted shutdown.
// These exceptions are re-thrown though as the assumption is that they are
// handled somewhere further up (outside of the Ice context).
#define ICE_IMPL_BEGIN try {
#define ICE_IMPL_END                                 \
	}                                                \
	catch (...) {                                    \
		cb->ice_exception(InternalErrorException()); \
		throw;                                       \
	}

#define ACCESS_Server_isRunning_READ
static void impl_Server_isRunning(const ::MumbleServer::AMD_Server_isRunningPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	FIND_SERVER;
	cb->ice_response(server != nullptr);

	ICE_IMPL_END
}

static void impl_Server_start(const ::MumbleServer::AMD_Server_startPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;
	if (server)
		cb->ice_exception(ServerBootedException());
	else if (!meta->boot(::Meta::getConnectionParameter(), static_cast< unsigned int >(server_id)))
		cb->ice_exception(ServerFailureException());
	else
		cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_stop(const ::MumbleServer::AMD_Server_stopPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	meta->kill(static_cast< unsigned int >(server_id));
	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_delete(const ::MumbleServer::AMD_Server_deletePtr cb, int server_id) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;
	if (server) {
		cb->ice_exception(ServerBootedException());
		return;
	}
	meta->dbWrapper.removeServer(static_cast< unsigned int >(server_id));
	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_addCallback(const MumbleServer::AMD_Server_addCallbackPtr cb, int server_id,
									const MumbleServer::ServerCallbackPrx &cbptr) {
	ICE_IMPL_BEGIN

	NEED_SERVER;

	try {
		const MumbleServer::ServerCallbackPrx &oneway =
			MumbleServer::ServerCallbackPrx::checkedCast(cbptr->ice_oneway()->ice_connectionCached(false));
		mi->addServerCallback(server, oneway);
		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
	}

	ICE_IMPL_END
}

static void impl_Server_removeCallback(const MumbleServer::AMD_Server_removeCallbackPtr cb, int server_id,
									   const MumbleServer::ServerCallbackPrx &cbptr) {
	ICE_IMPL_BEGIN

	NEED_SERVER;

	try {
		const MumbleServer::ServerCallbackPrx &oneway =
			MumbleServer::ServerCallbackPrx::uncheckedCast(cbptr->ice_oneway()->ice_connectionCached(false));
		mi->removeServerCallback(server, oneway);
		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
	}

	ICE_IMPL_END
}

static void impl_Server_setAuthenticator(const ::MumbleServer::AMD_Server_setAuthenticatorPtr &cb, int server_id,
										 const ::MumbleServer::ServerAuthenticatorPrx &aptr) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	if (mi->getServerAuthenticator(server))
		server->disconnectAuthenticator(mi);

	::MumbleServer::ServerAuthenticatorPrx prx;

	try {
		prx = ::MumbleServer::ServerAuthenticatorPrx::checkedCast(aptr->ice_connectionCached(false)->ice_timeout(5000));
		const ::MumbleServer::ServerUpdatingAuthenticatorPrx uprx =
			::MumbleServer::ServerUpdatingAuthenticatorPrx::checkedCast(prx);

		mi->setServerAuthenticator(server, prx);
		if (uprx)
			mi->setServerUpdatingAuthenticator(server, uprx);
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
		return;
	}

	if (prx)
		server->connectAuthenticator(mi);

	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_id_READ
static void impl_Server_id(const ::MumbleServer::AMD_Server_idPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	cb->ice_response(server_id);

	ICE_IMPL_END
}

#define ACCESS_Server_getConf_READ
static void impl_Server_getConf(const ::MumbleServer::AMD_Server_getConfPtr cb, int server_id,
								const ::std::string &key) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;
	if (key == "key" || key == "passphrase") {
		cb->ice_exception(WriteOnlyException());
	} else {
		std::string conf;
		meta->dbWrapper.getConfigurationTo(static_cast< unsigned int >(server_id), key, conf);
		cb->ice_response(iceString(conf));
	}

	ICE_IMPL_END
}

#define ACCESS_Server_getAllConf_READ
static void impl_Server_getAllConf(const ::MumbleServer::AMD_Server_getAllConfPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;

	::MumbleServer::ConfigMap cm;

	std::vector< std::pair< std::string, std::string > > configs =
		meta->dbWrapper.getAllConfigurations(static_cast< unsigned int >(server_id));
	for (const std::pair< std::string, std::string > &currentConf : configs) {
		if (currentConf.first == "key" || currentConf.first == "passphrase") {
			continue;
		}

		cm[iceString(currentConf.first)] = iceString(currentConf.second);
	}
	cb->ice_response(cm);

	ICE_IMPL_END
}

static void impl_Server_setConf(const ::MumbleServer::AMD_Server_setConfPtr cb, int server_id, const ::std::string &key,
								const ::std::string &value) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;
	meta->dbWrapper.setConfiguration(static_cast< unsigned int >(server_id), key, value);

	if (server) {
		QWriteLocker wl(&server->qrwlVoiceThread);
		server->setLiveConf(u8(key), u8(value));
	}

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_setSuperuserPassword(const ::MumbleServer::AMD_Server_setSuperuserPasswordPtr cb, int server_id,
											 const ::std::string &pw) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;
	meta->dbWrapper.setSuperUserPassword(static_cast< unsigned int >(server_id), pw);
	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_getLog_READ
static void impl_Server_getLog(const ::MumbleServer::AMD_Server_getLogPtr cb, int server_id, ::Ice::Int min,
							   ::Ice::Int max) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;

	::MumbleServer::LogList ll;

	std::vector< mumble::server::db::DBLogEntry > dblog =
		meta->dbWrapper.getLogs(static_cast< unsigned int >(server_id), static_cast< unsigned int >(min), max - min);
	for (const mumble::server::db::DBLogEntry &entry : dblog) {
		::MumbleServer::LogEntry le;
		logToLog(entry, le);
		ll.push_back(le);
	}
	cb->ice_response(ll);

	ICE_IMPL_END
}

#define ACCESS_Server_getLogLen_READ
static void impl_Server_getLogLen(const ::MumbleServer::AMD_Server_getLogLenPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER_EXISTS;

	std::size_t len = meta->dbWrapper.getLogSize(static_cast< unsigned int >(server_id));
	cb->ice_response(static_cast< Ice::Int >(len));

	ICE_IMPL_END
}

#define ACCESS_Server_getUsers_READ
static void impl_Server_getUsers(const ::MumbleServer::AMD_Server_getUsersPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	::MumbleServer::UserMap pm;
	for (const ::User *p : server->qhUsers) {
		::MumbleServer::User mp;
		if (static_cast< const ServerUser * >(p)->sState == ::ServerUser::Authenticated) {
			userToUser(p, mp);
			pm[static_cast< int >(p->uiSession)] = mp;
		}
	}
	cb->ice_response(pm);

	ICE_IMPL_END
}

#define ACCESS_Server_getChannels_READ
static void impl_Server_getChannels(const ::MumbleServer::AMD_Server_getChannelsPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	::MumbleServer::ChannelMap cm;
	for (const ::Channel *c : server->qhChannels) {
		::MumbleServer::Channel mc;
		channelToChannel(c, mc);
		cm[static_cast< int >(c->iId)] = mc;
	}
	cb->ice_response(cm);

	ICE_IMPL_END
}

static bool userSort(const ::User *a, const ::User *b) {
	return ::User::lessThan(a, b);
}

static bool channelSort(const ::Channel *a, const ::Channel *b) {
	return ::Channel::lessThan(a, b);
}

TreePtr recurseTree(const ::Channel *c) {
	TreePtr t = new Tree();
	channelToChannel(c, t->c);
	QList<::User * > users = c->qlUsers;
	std::sort(users.begin(), users.end(), userSort);

	for (const ::User *p : users) {
		::MumbleServer::User mp;
		userToUser(p, mp);
		t->users.push_back(mp);
	}

	QList<::Channel * > channels = c->qlChannels;
	std::sort(channels.begin(), channels.end(), channelSort);

	for (const ::Channel *chn : channels) {
		t->children.push_back(recurseTree(chn));
	}

	return t;
}

#define ACCESS_Server_getTree_READ
static void impl_Server_getTree(const ::MumbleServer::AMD_Server_getTreePtr cb, int server_id) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	cb->ice_response(recurseTree(server->qhChannels.value(0)));

	ICE_IMPL_END
}

#define ACCESS_Server_getCertificateList_READ
static void impl_Server_getCertificateList(const ::MumbleServer::AMD_Server_getCertificateListPtr cb, int server_id,
										   ::Ice::Int session) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	::MumbleServer::CertificateList certs;

	const QList< QSslCertificate > &certlist = user->peerCertificateChain();

	certs.resize(static_cast< std::size_t >(certlist.size()));
	for (int i = 0; i < certlist.size(); ++i) {
		::MumbleServer::CertificateDer der;
		QByteArray qba = certlist.at(i).toDer();
		der.resize(static_cast< std::size_t >(qba.size()));
		const char *ptr = qba.constData();
		for (unsigned int j = 0; j < static_cast< unsigned int >(qba.size()); ++j)
			der[j] = static_cast< unsigned char >(ptr[j]);
		certs[static_cast< std::size_t >(i)] = der;
	}
	cb->ice_response(certs);

	ICE_IMPL_END
}

#define ACCESS_Server_getBans_READ
static void impl_Server_getBans(const ::MumbleServer::AMD_Server_getBansPtr cb, int server_id) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	::MumbleServer::BanList bl;
	for (const ::Ban &ban : server->m_bans) {
		::MumbleServer::Ban mb;
		banToBan(ban, mb);
		bl.push_back(mb);
	}
	cb->ice_response(bl);

	ICE_IMPL_END
}

static void impl_Server_setBans(const ::MumbleServer::AMD_Server_setBansPtr cb, int server_id,
								const ::MumbleServer::BanList &bans) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	{
		std::vector<::Ban > next;
		next.reserve(bans.size());
		for (const ::MumbleServer::Ban &mb : bans) {
			::Ban ban;
			banToBan(mb, ban);
			if (!ban.isValid()) {
				cb->ice_exception(::MumbleServer::InvalidInputDataException());
				return;
			}
			next.push_back(std::move(ban));
		}

		QWriteLocker wl(&server->qrwlVoiceThread);
		server->m_bans = std::move(next);
	}

	server->m_dbWrapper.saveBans(server->iServerNum, server->m_bans);

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_kickUser(const ::MumbleServer::AMD_Server_kickUserPtr cb, int server_id, ::Ice::Int session,
								 const ::std::string &reason) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	MumbleProto::UserRemove mpur;
	mpur.set_session(static_cast< unsigned int >(session));
	mpur.set_reason(reason);
	server->sendAll(mpur);
	user->rejectConnection();
	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_sendMessage(const ::MumbleServer::AMD_Server_sendMessagePtr cb, int server_id,
									::Ice::Int session, const ::std::string &text) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	server->sendTextMessage(nullptr, user, false, u8(text));
	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_hasPermission_READ
static void impl_Server_hasPermission(const ::MumbleServer::AMD_Server_hasPermissionPtr cb, int server_id,
									  ::Ice::Int session, ::Ice::Int channelid, ::Ice::Int perm) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;
	NEED_CHANNEL;
	cb->ice_response(server->hasPermission(user, channel, static_cast< ChanACL::Perm >(perm)));

	ICE_IMPL_END
}

#define ACCESS_Server_effectivePermissions_READ
static void impl_Server_effectivePermissions(const ::MumbleServer::AMD_Server_effectivePermissionsPtr cb, int server_id,
											 ::Ice::Int session, ::Ice::Int channelid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;
	NEED_CHANNEL;
	cb->ice_response(static_cast< int >(server->effectivePermissions(user, channel)));

	ICE_IMPL_END
}

static void impl_Server_addContextCallback(const MumbleServer::AMD_Server_addContextCallbackPtr cb, int server_id,
										   ::Ice::Int session, const ::std::string &action, const ::std::string &text,
										   const ::MumbleServer::ServerContextCallbackPrx &cbptr, int ctx) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	const QMap< QString, ::MumbleServer::ServerContextCallbackPrx > &qmPrx =
		mi->getServerContextCallbacks(server)[session];

	if (!(ctx
		  & (MumbleProto::ContextActionModify_Context_Server | MumbleProto::ContextActionModify_Context_Channel
			 | MumbleProto::ContextActionModify_Context_User))) {
		cb->ice_exception(InvalidCallbackException());
		return;
	}

	try {
		const MumbleServer::ServerContextCallbackPrx &oneway = MumbleServer::ServerContextCallbackPrx::checkedCast(
			cbptr->ice_oneway()->ice_connectionCached(false)->ice_timeout(5000));
		if (qmPrx.contains(u8(action))) {
			// Since the server has no notion of the ctx part of the context action
			// make sure we remove them all clientside when overriding an old callback
			MumbleProto::ContextActionModify mpcam;
			mpcam.set_action(action);
			mpcam.set_operation(MumbleProto::ContextActionModify_Operation_Remove);
			server->sendMessage(user, mpcam);
		}
		mi->addServerContextCallback(server, session, u8(action), oneway);
		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
		return;
	}

	MumbleProto::ContextActionModify mpcam;
	mpcam.set_action(action);
	mpcam.set_text(text);
	mpcam.set_context(static_cast< unsigned int >(ctx));
	mpcam.set_operation(MumbleProto::ContextActionModify_Operation_Add);
	server->sendMessage(user, mpcam);

	ICE_IMPL_END
}

static void impl_Server_removeContextCallback(const MumbleServer::AMD_Server_removeContextCallbackPtr cb, int server_id,
											  const MumbleServer::ServerContextCallbackPrx &cbptr) {
	ICE_IMPL_BEGIN

	NEED_SERVER;

	const QMap< int, QMap< QString, ::MumbleServer::ServerContextCallbackPrx > > &qmPrx =
		mi->getServerContextCallbacks(server);

	try {
		const MumbleServer::ServerContextCallbackPrx &oneway = MumbleServer::ServerContextCallbackPrx::uncheckedCast(
			cbptr->ice_oneway()->ice_connectionCached(false)->ice_timeout(5000));

		for (int session : qmPrx.keys()) {
			ServerUser *user = server->qhUsers.value(static_cast< unsigned int >(session));
			const QMap< QString, ::MumbleServer::ServerContextCallbackPrx > &qm = qmPrx[session];
			for (const QString &act : qm.keys(oneway)) {
				mi->removeServerContextCallback(server, session, act);

				// Ask clients to remove the clientside callbacks
				if (user) {
					MumbleProto::ContextActionModify mpcam;
					mpcam.set_action(iceString(act));
					mpcam.set_operation(MumbleProto::ContextActionModify_Operation_Remove);
					server->sendMessage(user, mpcam);
				}
			}
		}

		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
	}

	ICE_IMPL_END
}

#define ACCESS_Server_getState_READ
static void impl_Server_getState(const ::MumbleServer::AMD_Server_getStatePtr cb, int server_id, ::Ice::Int session) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	::MumbleServer::User mp;
	userToUser(user, mp);
	cb->ice_response(mp);

	ICE_IMPL_END
}

static void impl_Server_setState(const ::MumbleServer::AMD_Server_setStatePtr cb, int server_id,
								 const ::MumbleServer::User &state) {
	ICE_IMPL_BEGIN

	int session = state.session;
	::Channel *channel;
	NEED_SERVER;
	NEED_PLAYER;
	NEED_CHANNEL_VAR(channel, state.channel);

	server->setUserState(user, channel, state.mute, state.deaf, state.suppress, state.prioritySpeaker, u8(state.name),
						 u8(state.comment));
	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_sendMessageChannel(const ::MumbleServer::AMD_Server_sendMessageChannelPtr cb, int server_id,
										   ::Ice::Int channelid, bool tree, const ::std::string &text) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;

	server->sendTextMessage(channel, nullptr, tree, u8(text));
	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_getChannelState_READ
static void impl_Server_getChannelState(const ::MumbleServer::AMD_Server_getChannelStatePtr cb, int server_id,
										::Ice::Int channelid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;

	::MumbleServer::Channel mc;
	channelToChannel(channel, mc);
	cb->ice_response(mc);

	ICE_IMPL_END
}

static void impl_Server_setChannelState(const ::MumbleServer::AMD_Server_setChannelStatePtr cb, int server_id,
										const ::MumbleServer::Channel &state) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;

	int channelid = state.id;
	NEED_SERVER;
	NEED_CHANNEL;
	::Channel *np = nullptr;
	if (channel->iId != 0) {
		NEED_CHANNEL_VAR(np, state.parent);
	}

	QString qsName = u8(state.name);

	QSet<::Channel * > newset;
	for (int linkid : state.links) {
		::Channel *cLink;
		NEED_CHANNEL_VAR(cLink, linkid);
		newset << cLink;
	}

	if (!server->canNest(np, channel)) {
		cb->ice_exception(::MumbleServer::NestingLimitException());
		return;
	}

	if (!server->setChannelState(channel, np, qsName, newset, u8(state.description), state.position))
		cb->ice_exception(::MumbleServer::InvalidChannelException());
	else
		cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_removeChannel(const ::MumbleServer::AMD_Server_removeChannelPtr cb, int server_id,
									  ::Ice::Int channelid) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	NEED_CHANNEL;

	if (!channel->cParent) {
		cb->ice_exception(::MumbleServer::InvalidChannelException());
	} else {
		server->removeChannel(channel);
		cb->ice_response();
	}

	ICE_IMPL_END
}

static void impl_Server_addChannel(const ::MumbleServer::AMD_Server_addChannelPtr cb, int server_id,
								   const ::std::string &name, ::Ice::Int parent) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	::Channel *p, *nc;
	NEED_CHANNEL_VAR(p, parent);

	if (!server->canNest(p)) {
		cb->ice_exception(::MumbleServer::NestingLimitException());
		return;
	}

	QString qsName = u8(name);

	nc = server->createNewChannel(p, qsName);
	if (!nc->bTemporary) {
		server->m_dbWrapper.updateChannelData(server->iServerNum, *nc);
	}

	unsigned int newid = nc->iId;

	MumbleProto::ChannelState mpcs;
	mpcs.set_channel_id(newid);
	mpcs.set_parent(static_cast< unsigned int >(parent));
	mpcs.set_name(name);
	server->sendAll(mpcs);

	cb->ice_response(static_cast< int >(newid));

	ICE_IMPL_END
}

#define ACCESS_Server_getACL_READ
static void impl_Server_getACL(const ::MumbleServer::AMD_Server_getACLPtr cb, int server_id, ::Ice::Int channelid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;

	::MumbleServer::ACLList acls;
	::MumbleServer::GroupList groups;

	QStack<::Channel * > chans;
	::Channel *p;
	p = channel;
	while (p) {
		chans.push(p);
		if ((p == channel) || (p->bInheritACL))
			p = p->cParent;
		else
			p = nullptr;
	}

	bool inherit                    = channel->bInheritACL;
	const QSet< QString > allgroups = ::Group::groupNames(channel);

	while (!chans.isEmpty()) {
		p = chans.pop();
		for (::ChanACL *acl : p->qlACL) {
			if ((p == channel) || (acl->bApplySubs)) {
				if (!acl->qsGroup.isEmpty() && !server->validateGroupACL(acl->qsGroup, allgroups)) {
					continue;
				}
				::MumbleServer::ACL ma;
				ACLtoACL(acl, ma);
				if (p != channel)
					ma.inherited = true;
				acls.push_back(ma);
			}
		}
	}

	p = channel->cParent;
	for (const QString &name : allgroups) {
		::Group *g  = channel->qhGroups.value(name);
		::Group *pg = p ? ::Group::getGroup(p, name) : nullptr;
		if (!g && !pg)
			continue;
		::MumbleServer::Group mg;
		groupToGroup(g ? g : pg, mg);
		QSet< int > members;
		if (pg)
			members = pg->members();
		if (g) {
			QVector< int > addVec    = g->qsAdd.values().toVector();
			QVector< int > removeVec = g->qsRemove.values().toVector();

			mg.add       = std::vector< int >(addVec.begin(), addVec.end());
			mg.remove    = std::vector< int >(removeVec.begin(), removeVec.end());
			mg.inherited = false;
			members += g->qsAdd;
			members -= g->qsRemove;
		} else {
			mg.inherited = true;
		}

		QVector< int > memberVec = members.values().toVector();
		mg.members               = std::vector< int >(memberVec.begin(), memberVec.end());
		groups.push_back(mg);
	}
	cb->ice_response(acls, groups, inherit);

	ICE_IMPL_END
}

static void impl_Server_setACL(const ::MumbleServer::AMD_Server_setACLPtr cb, int server_id, ::Ice::Int channelid,
							   const ::MumbleServer::ACLList &acls, const ::MumbleServer::GroupList &groups,
							   bool inherit) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	NEED_CHANNEL;

	// Looking up user IDs may query the authenticator and the DB, so it must not happen while holding the lock
	std::unordered_set< int > userIDs;
	for (const ::MumbleServer::Group &gi : groups) {
		userIDs.merge(std::unordered_set< int >(gi.add.begin(), gi.add.end()));
		userIDs.merge(std::unordered_set< int >(gi.remove.begin(), gi.remove.end()));
	}

	server->removeInvalidUserIDs(userIDs);

	{
		QWriteLocker locker(&server->qrwlVoiceThread);

		QHash< QString, QSet< int > > hOldTemp;
		for (::Group *g : channel->qhGroups) {
			hOldTemp.insert(g->qsName, g->qsTemporary);
			delete g;
		}
		for (::ChanACL *acl : channel->qlACL) {
			delete acl;
		}

		channel->qhGroups.clear();
		channel->qlACL.clear();

		channel->bInheritACL = inherit;
		for (const ::MumbleServer::Group &gi : groups) {
			QString name    = u8(gi.name);
			::Group *g      = new ::Group(channel, name);
			g->bInherit     = gi.inherit;
			g->bInheritable = gi.inheritable;

			for (int id : gi.add) {
				if (!userIDs.contains(id)) {
					continue;
				}
				g->qsAdd << static_cast< int >(id);
			}

			for (int id : gi.remove) {
				if (!userIDs.contains(id)) {
					continue;
				}
				g->qsRemove << static_cast< int >(id);
			}

			g->qsTemporary = hOldTemp.value(name);
		}

		const QSet< QString > allgroups = ::Group::groupNames(channel);

		for (const ::MumbleServer::ACL &ai : acls) {
			if (!ai.group.empty() && !server->validateGroupACL(u8(ai.group), allgroups)) {
				continue;
			}
			::ChanACL *acl  = new ChanACL(channel);
			acl->bApplyHere = ai.applyHere;
			acl->bApplySubs = ai.applySubs;
			acl->iUserId    = ai.userid;
			acl->qsGroup    = u8(ai.group);
			acl->pDeny      = static_cast< ChanACL::Permissions >(ai.deny) & ChanACL::All;
			acl->pAllow     = static_cast< ChanACL::Permissions >(ai.allow) & ChanACL::All;
		}
	}

	server->clearACLCache();
	if (!channel->bTemporary) {
		server->m_dbWrapper.updateChannelData(server->iServerNum, *channel);
	}
	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_getUserNames_READ
static void impl_Server_getUserNames(const ::MumbleServer::AMD_Server_getUserNamesPtr cb, int server_id,
									 const ::MumbleServer::IdList &ids) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	::MumbleServer::NameMap nm;
	for (int userid : ids) {
		nm[userid] = iceString(server->getRegisteredUserName(userid));
	}
	cb->ice_response(nm);

	ICE_IMPL_END
}

#define ACCESS_Server_getUserIds_READ
static void impl_Server_getUserIds(const ::MumbleServer::AMD_Server_getUserIdsPtr cb, int server_id,
								   const ::MumbleServer::NameList &names) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	::MumbleServer::IdMap im;
	for (const string &n : names) {
		QString name = u8(n);
		im[n]        = server->getRegisteredUserID(name);
	}
	cb->ice_response(im);

	ICE_IMPL_END
}

static void impl_Server_registerUser(const ::MumbleServer::AMD_Server_registerUserPtr cb, int server_id,
									 const ::MumbleServer::UserInfoMap &im) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	ServerUserInfo info;
	infoToInfo(im, info);

	int userid = server->registerUser(info);

	const auto passwordIt = im.find(::MumbleServer::UserInfo::UserPassword);
	if (userid >= 0 && passwordIt != im.end()) {
		QMap< int, QString > properties;
		properties.insert(static_cast< int >(::mumble::server::db::UserProperty::Password), u8(passwordIt->second));
		const auto kdfIt = im.find(::MumbleServer::UserInfo::UserKDFIterations);
		if (kdfIt != im.end()) {
			properties.insert(static_cast< int >(::mumble::server::db::UserProperty::kdfIterations), u8(kdfIt->second));
		}
		server->setUserProperties(userid, properties);
	}

	if (userid < 0)
		cb->ice_exception(InvalidUserException());
	else
		cb->ice_response(userid);

	ICE_IMPL_END
}

static void impl_Server_unregisterUser(const ::MumbleServer::AMD_Server_unregisterUserPtr cb, int server_id,
									   ::Ice::Int userid) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	bool success = server->unregisterUser(userid);

	if (!success) {
		cb->ice_exception(InvalidUserException());
	} else {
		cb->ice_response();
	}

	ICE_IMPL_END
}

static void impl_Server_updateRegistration(const ::MumbleServer::AMD_Server_updateRegistrationPtr cb, int server_id,
										   int id, const ::MumbleServer::UserInfoMap &im) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	if (server->getRegisteredUserName(id).isEmpty()) {
		cb->ice_exception(InvalidUserException());
		return;
	}

	QMap< int, QString > info;
	infoToInfo(im, info);

	if (!server->setUserProperties(id, info)) {
		cb->ice_exception(InvalidUserException());
		return;
	}

	const int nameKey    = static_cast< int >(::mumble::server::db::UserProperty::Name);
	const int commentKey = static_cast< int >(::mumble::server::db::UserProperty::Comment);
	if (info.contains(nameKey) || info.contains(commentKey)) {
		for (ServerUser *u : server->qhUsers) {
			if (u->iId == id)
				server->setUserState(u, u->cChannel, u->bMute, u->bDeaf, u->bSuppress, u->bPrioritySpeaker,
									 info.value(nameKey, u->qsName), info.value(commentKey, u->qsComment));
		}
	}

	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_getRegistration_READ
static void impl_Server_getRegistration(const ::MumbleServer::AMD_Server_getRegistrationPtr cb, int server_id,
										::Ice::Int userid) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	QMap< int, QString > info = server->getUserProperties(userid);

	if (info.isEmpty()) {
		cb->ice_exception(InvalidUserException());
		return;
	}

	MumbleServer::UserInfoMap im;
	infoToInfo(info, im);
	cb->ice_response(im);

	ICE_IMPL_END
}

#define ACCESS_Server_getRegisteredUsers_READ
static void impl_Server_getRegisteredUsers(const ::MumbleServer::AMD_Server_getRegisteredUsersPtr cb, int server_id,
										   const ::std::string &filter) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	MumbleServer::NameMap rpl;

	const std::vector<::UserInfo > l = server->getAllRegisteredUserProperties(u8(filter));
	for (const ::UserInfo &info : l) {
		rpl[info.user_id] = u8(info.name);
	}

	cb->ice_response(rpl);

	ICE_IMPL_END
}

#define ACCESS_Server_verifyPassword_READ
static void impl_Server_verifyPassword(const ::MumbleServer::AMD_Server_verifyPasswordPtr cb, int server_id,
									   const ::std::string &name, const ::std::string &pw) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	QString uname = u8(name);
	cb->ice_response(server->authenticate(uname, u8(pw)));

	ICE_IMPL_END
}

#define ACCESS_Server_getTexture_READ
static void impl_Server_getTexture(const ::MumbleServer::AMD_Server_getTexturePtr cb, int server_id,
								   ::Ice::Int userid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;

	if (server->getRegisteredUserName(userid).isEmpty()) {
		cb->ice_exception(InvalidUserException());
		return;
	}

	const QByteArray &qba = server->getTexture(userid);

	::MumbleServer::Texture tex;
	tex.resize(static_cast< std::size_t >(qba.size()));
	const char *ptr = qba.constData();
	for (unsigned int i = 0; i < static_cast< unsigned int >(qba.size()); ++i)
		tex[i] = static_cast< unsigned char >(ptr[i]);

	cb->ice_response(tex);

	ICE_IMPL_END
}

static void impl_Server_setTexture(const ::MumbleServer::AMD_Server_setTexturePtr cb, int server_id, ::Ice::Int userid,
								   const ::MumbleServer::Texture &tex) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	if (server->getRegisteredUserName(userid).isEmpty()) {
		cb->ice_exception(InvalidUserException());
		return;
	}

	QByteArray qba(static_cast< int >(tex.size()), 0);
	char *ptr = qba.data();
	for (unsigned int i = 0; i < tex.size(); ++i)
		ptr[i] = static_cast< char >(tex[i]);

	ServerUserInfo info;
	info.iId = userid;
	if (!server->storeTexture(info, qba)) {
		cb->ice_exception(InvalidTextureException());
	} else {
		ServerUser *user = server->qhUsers.value(static_cast< unsigned int >(userid));
		if (user) {
			MumbleProto::UserState mpus;
			mpus.set_session(user->uiSession);
			mpus.set_texture(blob(user->qbaTexture));

			server->sendAll(mpus, Version::fromComponents(1, 2, 2), Version::CompareMode::LessThan);
			if (!user->qbaTextureHash.isEmpty()) {
				mpus.clear_texture();
				mpus.set_texture_hash(blob(user->qbaTextureHash));
			}
			server->sendAll(mpus, Version::fromComponents(1, 2, 2), Version::CompareMode::AtLeast);
		}

		cb->ice_response();
	}

	ICE_IMPL_END
}

#define ACCESS_Server_getUptime_READ
static void impl_Server_getUptime(const ::MumbleServer::AMD_Server_getUptimePtr cb, int server_id) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	cb->ice_response(static_cast< int >(server->tUptime.elapsed< std::chrono::seconds >().count()));

	ICE_IMPL_END
}

static void impl_Server_updateCertificate(const ::MumbleServer::AMD_Server_updateCertificatePtr cb, int server_id,
										  const ::std::string &certificate, const ::std::string &privateKey,
										  const ::std::string &passphrase) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;

	QByteArray certPem(certificate.c_str());
	QByteArray privateKeyPem(privateKey.c_str());
	QByteArray passphraseBytes(passphrase.c_str());

	// Verify that we can load the certificate.
	QSslCertificate cert(certPem);
	if (cert.isNull()) {
		ERR_clear_error();
		cb->ice_exception(InvalidInputDataException());
		return;
	}

	// Verify that we can load the private key.
	QSslKey privKey = ::Server::privateKeyFromPEM(privateKeyPem, passphraseBytes);
	if (privKey.isNull()) {
		ERR_clear_error();
		cb->ice_exception(InvalidInputDataException());
		return;
	}

	// Ensure that the private key is usable with the given
	// certificate.
	if (!::Server::isKeyForCert(privKey, cert)) {
		ERR_clear_error();
		cb->ice_exception(InvalidInputDataException());
		return;
	}

	// All our sanity checks passed.
	// The certificate and private key are usable, so
	// update the server to use them.
	server->m_dbWrapper.setConfiguration(server->iServerNum, "certificate", u8(certificate).toStdString());
	server->m_dbWrapper.setConfiguration(server->iServerNum, "key", u8(privateKey).toStdString());
	server->m_dbWrapper.setConfiguration(server->iServerNum, "passphrase", u8(passphrase).toStdString());
	{
		QWriteLocker wl(&server->qrwlVoiceThread);
		server->initializeCert();
	}

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_startListening(const ::MumbleServer::AMD_Server_startListeningPtr cb, int server_id,
									   int session, int channelid) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	NEED_CHANNEL;
	NEED_PLAYER;

	server->startListeningToChannel(user, channel);

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_stopListening(const ::MumbleServer::AMD_Server_stopListeningPtr cb, int server_id, int session,
									  int channelid) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	NEED_CHANNEL;
	NEED_PLAYER;

	server->stopListeningToChannel(user, channel);

	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_isListening_READ
static void impl_Server_isListening(const ::MumbleServer::AMD_Server_isListeningPtr cb, int server_id, int session,
									int channelid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;
	NEED_PLAYER;

	cb->ice_response(server->m_channelListenerManager.isListening(user->uiSession, channel->iId));

	ICE_IMPL_END
}

#define ACCESS_Server_getListeningChannels_READ
static void impl_Server_getListeningChannels(const ::MumbleServer::AMD_Server_getListeningChannelsPtr cb, int server_id,
											 int session) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	::MumbleServer::IntList channelIDs;
	for (unsigned int currentChannelID : server->m_channelListenerManager.getListenedChannelsForUser(user->uiSession)) {
		channelIDs.push_back(static_cast< int >(currentChannelID));
	}

	cb->ice_response(channelIDs);

	ICE_IMPL_END
}

#define ACCESS_Server_getListeningUsers_READ
static void impl_Server_getListeningUsers(const ::MumbleServer::AMD_Server_getListeningUsersPtr cb, int server_id,
										  int channelid) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;

	::MumbleServer::IntList userSessions;
	for (unsigned int currentSession : server->m_channelListenerManager.getListenersForChannel(channel->iId)) {
		userSessions.push_back(static_cast< int >(currentSession));
	}

	cb->ice_response(userSessions);

	ICE_IMPL_END
}

static void impl_Server_sendWelcomeMessage(const ::MumbleServer::AMD_Server_sendWelcomeMessagePtr cb, int server_id,
										   ::MumbleServer::IdList receiverUserIDs) {
	ICE_IMPL_BEGIN

	NEED_SERVER;

	for (int session : receiverUserIDs) {
		NEED_PLAYER;

		server->sendWelcomeMessageTo(user);
	}

	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Server_getListenerVolumeAdjustment_READ
static void impl_Server_getListenerVolumeAdjustment(const ::MumbleServer::AMD_Server_getListenerVolumeAdjustmentPtr cb,
													int server_id, int channelid, int session) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_CHANNEL;
	NEED_PLAYER;

	cb->ice_response(
		server->m_channelListenerManager.getListenerVolumeAdjustment(user->uiSession, channel->iId).factor);

	ICE_IMPL_END
}

static void impl_Server_setListenerVolumeAdjustment(const ::MumbleServer::AMD_Server_setListenerVolumeAdjustmentPtr cb,
													int server_id, int channelid, int session, float volumeAdjustment) {
	ICE_IMPL_BEGIN

	VERIFY_DB_NOT_IN_READONLY;
	NEED_SERVER;
	NEED_CHANNEL;
	NEED_PLAYER;
	REQUIRE_EXISTING_LISTENER(user, channel);

	server->setListenerVolumeAdjustment(user, channel, VolumeAdjustment::fromFactor(volumeAdjustment));

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_addUserToGroup(const ::MumbleServer::AMD_Server_addUserToGroupPtr cb, int server_id,
									   ::Ice::Int channelid, ::Ice::Int session, const ::std::string &group) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;
	NEED_CHANNEL;

	QString qsgroup = u8(group);
	if (qsgroup.isEmpty()) {
		cb->ice_exception(InvalidChannelException());
		return;
	}

	{
		QWriteLocker wl(&server->qrwlVoiceThread);

		::Group *g = channel->qhGroups.value(qsgroup);
		if (!g)
			g = new ::Group(channel, qsgroup);

		g->qsTemporary.insert(-session);
	}

	server->clearACLCache(user);

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_removeUserFromGroup(const ::MumbleServer::AMD_Server_removeUserFromGroupPtr cb, int server_id,
											::Ice::Int channelid, ::Ice::Int session, const ::std::string &group) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;
	NEED_CHANNEL;

	QString qsgroup = u8(group);
	if (qsgroup.isEmpty()) {
		cb->ice_exception(InvalidChannelException());
		return;
	}

	{
		QWriteLocker qrwl(&server->qrwlVoiceThread);

		::Group *g = channel->qhGroups.value(qsgroup);
		if (!g)
			g = new ::Group(channel, qsgroup);

		g->qsTemporary.remove(-session);
	}

	server->clearACLCache(user);

	cb->ice_response();

	ICE_IMPL_END
}

static void impl_Server_redirectWhisperGroup(const ::MumbleServer::AMD_Server_redirectWhisperGroupPtr cb, int server_id,
											 ::Ice::Int session, const ::std::string &source,
											 const ::std::string &target) {
	ICE_IMPL_BEGIN

	NEED_SERVER;
	NEED_PLAYER;

	QString qssource = u8(source);
	QString qstarget = u8(target);

	{
		QWriteLocker wl(&server->qrwlVoiceThread);

		if (qstarget.isEmpty())
			user->qmWhisperRedirect.remove(qssource);
		else
			user->qmWhisperRedirect.insert(qssource, qstarget);
	}

	server->clearACLCache(user);

	cb->ice_response();

	ICE_IMPL_END
}

#define ACCESS_Meta_getSliceChecksums_ALL
static void impl_Meta_getSliceChecksums(const ::MumbleServer::AMD_Meta_getSliceChecksumsPtr cb,
										const Ice::ObjectAdapterPtr) {
	ICE_IMPL_BEGIN

	cb->ice_response(::Ice::sliceChecksums());

	ICE_IMPL_END
}

#define ACCESS_Meta_getServer_READ
static void impl_Meta_getServer(const ::MumbleServer::AMD_Meta_getServerPtr cb, const Ice::ObjectAdapterPtr adapter,
								::Ice::Int id) {
	ICE_IMPL_BEGIN

	if (!meta->dbWrapper.serverExists(static_cast< unsigned int >(id))) {
		cb->ice_response(nullptr);
	} else {
		cb->ice_response(idToProxy(static_cast< unsigned int >(id), adapter));
	}

	ICE_IMPL_END
}

static void impl_Meta_newServer(const ::MumbleServer::AMD_Meta_newServerPtr cb, const Ice::ObjectAdapterPtr adapter) {
	ICE_IMPL_BEGIN

	cb->ice_response(idToProxy(meta->dbWrapper.addServer(), adapter));

	ICE_IMPL_END
}

#define ACCESS_Meta_getAllServers_READ
static void impl_Meta_getAllServers(const ::MumbleServer::AMD_Meta_getAllServersPtr cb,
									const Ice::ObjectAdapterPtr adapter) {
	ICE_IMPL_BEGIN

	::MumbleServer::ServerList sl;

	for (unsigned int id : meta->dbWrapper.getAllServers()) {
		sl.push_back(idToProxy(id, adapter));
	}
	cb->ice_response(sl);

	ICE_IMPL_END
}

#define ACCESS_Meta_getDefaultConf_READ
static void impl_Meta_getDefaultConf(const ::MumbleServer::AMD_Meta_getDefaultConfPtr cb, const Ice::ObjectAdapterPtr) {
	ICE_IMPL_BEGIN

	::MumbleServer::ConfigMap cm;
	QMap< QString, QString >::const_iterator i;
	for (i = ::Meta::mp->qmConfig.constBegin(); i != ::Meta::mp->qmConfig.constEnd(); ++i) {
		if (i.key() == "key" || i.key() == "passphrase")
			continue;
		cm[iceString(i.key())] = iceString(i.value());
	}
	cb->ice_response(cm);

	ICE_IMPL_END
}

#define ACCESS_Meta_getBootedServers_READ
static void impl_Meta_getBootedServers(const ::MumbleServer::AMD_Meta_getBootedServersPtr cb,
									   const Ice::ObjectAdapterPtr adapter) {
	ICE_IMPL_BEGIN

	::MumbleServer::ServerList sl;

	for (unsigned int id : meta->qhServers.keys()) {
		sl.push_back(idToProxy(id, adapter));
	}

	cb->ice_response(sl);

	ICE_IMPL_END
}

#define ACCESS_Meta_getVersion_ALL
static void impl_Meta_getVersion(const ::MumbleServer::AMD_Meta_getVersionPtr cb, const Ice::ObjectAdapterPtr) {
	ICE_IMPL_BEGIN

	Version::component_t major, minor, patch;
	QString txt;
	::Meta::getVersion(major, minor, patch, txt);
	cb->ice_response(major, minor, patch, iceString(txt));

	ICE_IMPL_END
}

static void impl_Meta_addCallback(const MumbleServer::AMD_Meta_addCallbackPtr cb, const Ice::ObjectAdapterPtr,
								  const MumbleServer::MetaCallbackPrx &cbptr) {
	ICE_IMPL_BEGIN

	try {
		const MumbleServer::MetaCallbackPrx &oneway = MumbleServer::MetaCallbackPrx::checkedCast(
			cbptr->ice_oneway()->ice_connectionCached(false)->ice_timeout(5000));
		mi->addMetaCallback(oneway);
		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
	}

	ICE_IMPL_END
}

static void impl_Meta_removeCallback(const MumbleServer::AMD_Meta_removeCallbackPtr cb, const Ice::ObjectAdapterPtr,
									 const MumbleServer::MetaCallbackPrx &cbptr) {
	ICE_IMPL_BEGIN

	try {
		const MumbleServer::MetaCallbackPrx &oneway = MumbleServer::MetaCallbackPrx::uncheckedCast(
			cbptr->ice_oneway()->ice_connectionCached(false)->ice_timeout(5000));
		mi->removeMetaCallback(oneway);
		cb->ice_response();
	} catch (...) {
		cb->ice_exception(InvalidCallbackException());
	}

	ICE_IMPL_END
}

#define ACCESS_Meta_getUptime_ALL
static void impl_Meta_getUptime(const ::MumbleServer::AMD_Meta_getUptimePtr cb, const Ice::ObjectAdapterPtr) {
	ICE_IMPL_BEGIN

	cb->ice_response(static_cast< int >(meta->tUptime.elapsed< std::chrono::seconds >().count()));

	ICE_IMPL_END
}

#define ACCESS_Meta_getAssumedDatabaseState_READ
static void impl_Meta_getAssumedDatabaseState(const ::MumbleServer::AMD_Meta_getAssumedDatabaseStatePtr cb,
											  const Ice::ObjectAdapterPtr) {
	cb->ice_response(dbstateToDBState(meta->assumedDBState));
}

static void impl_Meta_setAssumedDatabaseState(const ::MumbleServer::AMD_Meta_setAssumedDatabaseStatePtr cb,
											  const Ice::ObjectAdapterPtr, ::MumbleServer::DBState state) {
	meta->assumedDBState = dbstateToDBState(state);

	cb->ice_response();
}

#undef ICE_IMPL_BEGIN
#undef ICE_IMPL_END

#include "MumbleServerIceWrapper.cpp"

#undef FIND_SERVER
#undef NEED_SERVER_EXISTS
#undef NEED_SERVER
#undef NEED_PLAYER
#undef NEED_CHANNEL_VAR
#undef NEED_CHANNEL
#undef VERIFY_DB_NOT_IN_READONLY
#undef ACCESS_Server_isRunning_READ
#undef ACCESS_Server_id_READ
#undef ACCESS_Server_getConf_READ
#undef ACCESS_Server_getAllConf_READ
#undef ACCESS_Server_getLog_READ
#undef ACCESS_Server_getLogLen_READ
#undef ACCESS_Server_getUsers_READ
#undef ACCESS_Server_getChannels_READ
#undef ACCESS_Server_getTree_READ
#undef ACCESS_Server_getCertificateList_READ
#undef ACCESS_Server_getBans_READ
#undef ACCESS_Server_hasPermission_READ
#undef ACCESS_Server_effectivePermissions_READ
#undef ACCESS_Server_getState_READ
#undef ACCESS_Server_getChannelState_READ
#undef ACCESS_Server_getACL_READ
#undef ACCESS_Server_getUserNames_READ
#undef ACCESS_Server_getUserIds_READ
#undef ACCESS_Server_getRegistration_READ
#undef ACCESS_Server_getRegisteredUsers_READ
#undef ACCESS_Server_verifyPassword_READ
#undef ACCESS_Server_getTexture_READ
#undef ACCESS_Server_getUptime_READ
#undef ACCESS_Server_isListening_READ
#undef ACCESS_Server_getListeningChannels_READ
#undef ACCESS_Server_getListeningUsers_READ
#undef ACCESS_Server_getListenerVolumeAdjustment_READ
#undef ACCESS_Meta_getSliceChecksums_ALL
#undef ACCESS_Meta_getServer_READ
#undef ACCESS_Meta_getAllServers_READ
#undef ACCESS_Meta_getDefaultConf_READ
#undef ACCESS_Meta_getBootedServers_READ
#undef ACCESS_Meta_getVersion_ALL
#undef ACCESS_Meta_getUptime_ALL
#undef ACCESS_Meta_getAssumedDatabaseState_READ
