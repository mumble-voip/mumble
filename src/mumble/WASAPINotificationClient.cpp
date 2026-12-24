// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#include "MainWindow.h"

#include "WASAPINotificationClient.h"
#include "Global.h"

#include <QtCore/QMutexLocker>

#include <mutex>

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::OnDefaultDeviceChanged(EDataFlow flow, ERole role,
																		   LPCWSTR pwstrDefaultDevice) {
	const QString device = QString::fromWCharArray(pwstrDefaultDevice);

	qInfo() << "WASAPINotificationClient: Default device changed flow=" << flow << "role=" << role << "device"
			<< device;

	QMutexLocker lock(&listsMutex);
	if (((wantDefaultCount > 0) || !usedDefaultDevices.empty()) && role == eCommunications) {
		restartAudio();
	} else {
		qInfo() << "WASAPINotificationClient: Ignoring default device change: wantDefaultCount="
				<< wantDefaultCount.load() << "usedDefaultDevices=" << usedDefaultDevices;
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::OnPropertyValueChanged(LPCWSTR pwstrDeviceId,
																		   const PROPERTYKEY key) {
	const QString device = QString::fromWCharArray(pwstrDeviceId);

	const bool formatChanged        = (key == PKEY_AudioEngine_DeviceFormat);
	const bool channelConfigChanged = (key == PKEY_AudioEndpoint_PhysicalSpeakers);

	QMutexLocker lock(&listsMutex);
	if ((formatChanged || channelConfigChanged)
		&& (usedDevices.contains(device) || usedDefaultDevices.contains(device))) {
		qDebug() << "WASAPINotificationClient: Property changed device=" << device << "formatChanged=" << formatChanged
				 << "channelConfigChanged=" << channelConfigChanged;

		restartAudio();
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::OnDeviceAdded(LPCWSTR pwstrDeviceId) {
	const QString device = QString::fromWCharArray(pwstrDeviceId);
	qInfo() << "WASAPINotificationClient: Device added=" << device;

	QMutexLocker lock(&listsMutex);
	if (wantedDevices.contains(device)) {
		restartAudio();
	} else {
		qInfo() << "WASAPINotificationClient: Ignoring added device, wantedDevices=" << wantedDevices;
	}

	return S_OK;
}

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::OnDeviceRemoved(LPCWSTR pwstrDeviceId) {
	const QString device = QString::fromWCharArray(pwstrDeviceId);
	qInfo() << "WASAPINotificationClient: Device removed=" << device;

	QMutexLocker lock(&listsMutex);
	if (usedDefaultDevices.contains(device) || usedDevices.contains(device)) {
		restartAudio();
	} else {
		qInfo() << "WASAPINotificationClient: Ignoring removed device, usedDefaultDevices=" << usedDefaultDevices
				<< "usedDevices=" << usedDevices;
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) {
	const QString device = QString::fromWCharArray(pwstrDeviceId);

	qInfo() << "WASAPINotificationClient: Device state changed newState=" << dwNewState << "device=" << device;

	switch (dwNewState) {
		case DEVICE_STATE_ACTIVE:
			return OnDeviceAdded(pwstrDeviceId);
		case DEVICE_STATE_DISABLED:
		case DEVICE_STATE_NOTPRESENT:
		case DEVICE_STATE_UNPLUGGED:
			return OnDeviceRemoved(pwstrDeviceId);
	}

	return S_OK;
}

HRESULT STDMETHODCALLTYPE WASAPINotificationClient::QueryInterface(REFIID riid, VOID **ppvInterface) {
	if (IID_IUnknown == riid) {
		*ppvInterface = (IUnknown *) this;
		AddRef();
	} else if (__uuidof(IMMNotificationClient) == riid) {
		*ppvInterface = (IMMNotificationClient *) this;
		AddRef();
	} else {
		*ppvInterface = nullptr;
		return E_NOINTERFACE;
	}
	return S_OK;
}

ULONG STDMETHODCALLTYPE WASAPINotificationClient::AddRef() {
	return InterlockedIncrement(&_cRef);
}

ULONG STDMETHODCALLTYPE WASAPINotificationClient::Release() {
	// We hold a ref to ourselves all the time (static singleton) so no
	// need to clean ourselves up or anything.
	ULONG ulRef = InterlockedDecrement(&_cRef);
	Q_ASSERT(ulRef > 0);
	return ulRef;
}


void WASAPINotificationClient::incrementWantDefault() {
	wantDefaultCount += 1;
}
void WASAPINotificationClient::decrementWantDefault() {
	wantDefaultCount -= 1;
}
void WASAPINotificationClient::_clearWantDefaultDeviceCount() {
	wantDefaultCount = 0;
}

void WASAPINotificationClient::enlistDefaultDeviceAsUsed(const QString &device) {
	QMutexLocker lock(&listsMutex);
	if (!usedDefaultDevices.contains(device)) {
		usedDefaultDevices.append(device);
		_enlistDeviceAsUsed(device);
	}
}

void WASAPINotificationClient::unlistDefaultDeviceAsUsed(const QString &device) {
	QMutexLocker lock(&listsMutex);
	usedDefaultDevices.removeOne(device);
}

void WASAPINotificationClient::_enlistDeviceAsUsed(const QString &device) {
	if (!usedDevices.contains(device)) {
		usedDevices.append(device);
	}
}

void WASAPINotificationClient::enlistDeviceAsUsed(const QString &device) {
	QMutexLocker lock(&listsMutex);
	_enlistDeviceAsUsed(device);
}

void WASAPINotificationClient::unlistDeviceAsUsed(const QString &device) {
	QMutexLocker lock(&listsMutex);
	usedDevices.removeOne(device);
}

void WASAPINotificationClient::_enlistDeviceAsWanted(const QString &device) {
	if (!wantedDevices.contains(device)) {
		wantedDevices.append(device);
	}
}

void WASAPINotificationClient::enlistDeviceAsWanted(const QString &device) {
	qDebug() << "WASAPINotificationClient: Device wanted=" << device;
	QMutexLocker lock(&listsMutex);
	_enlistDeviceAsWanted(device);
}

void WASAPINotificationClient::unlistDeviceAsWanted(const QString &device) {
	qDebug() << "WASAPINotificationClient: Device unwanted=" << device;
	QMutexLocker lock(&listsMutex);
	wantedDevices.removeOne(device);
}

void WASAPINotificationClient::_clearUsedDefaultDeviceList() {
	usedDefaultDevices.clear();
}

void WASAPINotificationClient::clearUsedDefaultDeviceList() {
	QMutexLocker lock(&listsMutex);
	_clearUsedDefaultDeviceList();
}

void WASAPINotificationClient::_clearUsedDeviceList() {
	usedDevices.clear();
}

void WASAPINotificationClient::clearUsedDeviceList() {
	QMutexLocker lock(&listsMutex);
	_clearUsedDeviceList();
}

void WASAPINotificationClient::_clearWantedDeviceList() {
	wantedDevices.clear();
}

void WASAPINotificationClient::clearWantedDeviceList() {
	QMutexLocker lock(&listsMutex);
	_clearWantedDeviceList();
}

void WASAPINotificationClient::doGetOnce() {
	(void) WASAPINotificationClient::doGet();
}

WASAPINotificationClient &WASAPINotificationClient::doGet() {
	static WASAPINotificationClient instance;
	return instance;
}

static std::once_flag notification_client_init_once;

WASAPINotificationClient &WASAPINotificationClient::get() {
	// Hacky way of making sure we get a thread-safe yet lazy initialization of the static.
	std::call_once(notification_client_init_once, &WASAPINotificationClient::doGetOnce);
	return doGet();
}

WASAPINotificationClient::WASAPINotificationClient() : QObject(), pEnumerator(0), listsMutex() {
	AddRef(); // Static singleton, always has a self-reference

	HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
								  reinterpret_cast< void ** >(&pEnumerator));
	if (!pEnumerator || FAILED(hr)) {
		if (pEnumerator) {
			pEnumerator->Release();
			pEnumerator = 0;
		}
		qWarning() << "WASAPINotificationClient: Failed to create enumerator, will not receive notifications";
		return;
	}

	Global::get().mw->connect(this, SIGNAL(doResetAudio()), SLOT(onResetAudio()), Qt::QueuedConnection);

	pEnumerator->RegisterEndpointNotificationCallback(this);
}

WASAPINotificationClient::~WASAPINotificationClient() {
	if (pEnumerator)
		pEnumerator->Release();
}

void WASAPINotificationClient::restartAudio() {
	qWarning() << "WASAPINotificationClient: Triggering audio reset: usedDefaultDevices=" << usedDefaultDevices
			   << "wantDefaultCount=" << wantDefaultCount.load() << "usedDevices=" << usedDevices
			   << "wantedDevices=" << wantedDevices;
	_clearUsedDefaultDeviceList();
	_clearWantDefaultDeviceCount();
	_clearUsedDeviceList();
	_clearWantedDeviceList();
	emit doResetAudio();
}
