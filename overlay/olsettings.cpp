// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#include "olsettings.h"

#include "lib.h" // include lib.h for Windows headers...
#include "util.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

#include "overlay_blacklist.h"
#include "overlay_launchers.h"
#include "overlay_whitelist.h"

// Get the default blacklist (from overlay_blacklist.h) as a string vector.
static std::vector< std::string > defaultBlacklistVector() {
	std::vector< std::string > out;
	size_t i = 0;
	while (overlayBlacklist[i]) {
		out.push_back(std::string(overlayBlacklist[i]));
		i++;
	}
	return out;
}

// Get the default whitelist (from overlay_whitelist.h) as a string vector.
static std::vector< std::string > defaultWhitelistVector() {
	std::vector< std::string > out;
	size_t i = 0;
	while (overlayWhitelist[i]) {
		out.push_back(std::string(overlayWhitelist[i]));
		i++;
	}
	return out;
}

// Get the default launcher list (from overlay_launchers.h) as a string vector.
static std::vector< std::string > defaultLaunchersVector() {
	std::vector< std::string > out;
	size_t i = 0;
	while (overlayLaunchers[i]) {
		out.push_back(std::string(overlayLaunchers[i]));
		i++;
	}
	return out;
}

// Read a REG_MULTI_SZ value from the Windows registry and return it as a string vector.
// Returns an empty vector on failure.
//
// The client writes these lists via Qt QSettings as UTF-16, so we read the
// registry with the wide (W) APIs and convert to UTF-8 here. That way
// non-ASCII characters in paths/names survive instead of collapsing to '?'.
static std::vector< std::string > regReadMultiString(HKEY key, const std::string &subKey,
													 const std::string &valueName) {
	std::vector< std::string > out;

	auto toWide = [](const std::string &s) -> std::wstring {
		if (s.empty()) {
			return std::wstring();
		}
		int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast< int >(s.size()), nullptr, 0);
		if (n <= 0) {
			return std::wstring();
		}
		std::wstring w(static_cast< size_t >(n), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast< int >(s.size()), &w[0], n);
		return w;
	};

	std::wstring wSubKey = toWide(subKey);
	std::wstring wValueName = toWide(valueName);

	WCHAR *buf = nullptr;

	[&]() {
		LONG err          = 0;
		HKEY subKeyHandle = 0;

		err = RegOpenKeyExW(key, wSubKey.c_str(), 0, KEY_READ, &subKeyHandle);
		if (err != ERROR_SUCCESS) {
			return;
		}

		auto closeKey = [&]() {
			if (subKeyHandle) {
				RegCloseKey(subKeyHandle);
				subKeyHandle = 0;
			}
		};

		DWORD sz   = 0;
		DWORD type = 0;
		err        = RegQueryValueExW(subKeyHandle, wValueName.c_str(), nullptr, &type, nullptr, &sz);
		if (err != ERROR_SUCCESS) {
			closeKey();
			return;
		}

		if (type != REG_MULTI_SZ) {
			closeKey();
			return;
		}

		// If the size is longer than 4MB, treat it as an error.
		if (sz > 4 * 1024 * 1024) {
			closeKey();
			return;
		}

		buf = reinterpret_cast< WCHAR * >(malloc(sz));
		if (!buf) {
			closeKey();
			return;
		}

		err = RegQueryValueExW(subKeyHandle, wValueName.c_str(), nullptr, &type,
							   reinterpret_cast< BYTE * >(buf), &sz);
		if (err != ERROR_SUCCESS) {
			closeKey();
			return;
		}

		size_t begin = 0;
		size_t nwch  = sz / sizeof(WCHAR);
		for (size_t i = 0; i < nwch; i++) {
			if (buf[i] == 0) {
				size_t len = i - begin;
				if (len > 0) {
					int need = WideCharToMultiByte(CP_UTF8, 0,
												   reinterpret_cast< LPCWCH >(&buf[begin]),
												   static_cast< int >(len), nullptr, 0, nullptr, nullptr);
					if (need > 0) {
						std::string s(static_cast< size_t >(need), '\0');
						WideCharToMultiByte(CP_UTF8, 0,
											reinterpret_cast< LPCWCH >(&buf[begin]),
											static_cast< int >(len), &s[0], need, nullptr, nullptr);
						out.push_back(s);
					}
				}
				begin = i + 1;
			}
		}

		closeKey();
	}();

	free(buf);
	return out;
}

// Get the Mumble client's configured overlay exclusion mode as an integer.
// Returns -1 if the function could not read the value from the Windows registry.
static int getModeInternal() {
	LONG err   = 0;
	HKEY key   = nullptr;
	DWORD mode = -1;

	err = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Mumble\\Mumble\\overlay", 0, KEY_READ, &key);
	if (err != ERROR_SUCCESS) {
		return -1;
	}

	DWORD sz = sizeof(mode);
	err      = RegQueryValueExW(key, L"mode", nullptr, nullptr, reinterpret_cast< BYTE * >(&mode), &sz);
	if (err != ERROR_SUCCESS) {
		RegCloseKey(key);
		return -1;
	}
	if (sz != sizeof(mode)) {
		RegCloseKey(key);
		return -1;
	}

	RegCloseKey(key);
	return static_cast< int >(mode);
}

OverlayExclusionMode SettingsGetExclusionMode() {
	int mode = getModeInternal();
	if (mode == -1) {
		// If no exclusion mode is set in the registry,
		// use the launcher filter.
		return LauncherFilterExclusionMode;
	}
	return static_cast< OverlayExclusionMode >(mode);
}

std::vector< std::string > SettingsGetLaunchers() {
	std::vector< std::string > defaultLaunchers = vlowercase(defaultLaunchersVector());
	std::vector< std::string > userLaunchers =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "launchers"));
	std::vector< std::string > userExcludedLaunchers =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "launchersexclude"));
	std::sort(defaultLaunchers.begin(), defaultLaunchers.end());
	std::sort(userExcludedLaunchers.begin(), userExcludedLaunchers.end());
	std::vector< std::string > actualExcludedLaunchers = vintersect(defaultLaunchers, userExcludedLaunchers);
	std::vector< std::string > merged = vmerge(defaultLaunchers, userLaunchers);
	std::sort(merged.begin(), merged.end());
	return vexclude(merged, actualExcludedLaunchers);
}

std::vector< std::string > SettingsGetWhitelist() {
	std::vector< std::string > defaultWhitelist = vlowercase(defaultWhitelistVector());
	// We don't consider Mumble's built-in whitelist when in WhitelistExclusionMode.
	// The built-in whitelist is only used in LauncherFilterExclusionMode.
	if (SettingsGetExclusionMode() == WhitelistExclusionMode) {
		defaultWhitelist = std::vector< std::string >();
	}
	std::vector< std::string > userWhitelist =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "whitelist"));
	std::vector< std::string > userExcludedWhitelistEntries =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "whitelistexclude"));
	std::sort(defaultWhitelist.begin(), defaultWhitelist.end());
	std::sort(userExcludedWhitelistEntries.begin(), userExcludedWhitelistEntries.end());
	std::vector< std::string > actualExcludedWhitelistEntries =
		vintersect(defaultWhitelist, userExcludedWhitelistEntries);
	std::vector< std::string > merged = vmerge(defaultWhitelist, userWhitelist);
	std::sort(merged.begin(), merged.end());
	return vexclude(merged, actualExcludedWhitelistEntries);
}

std::vector< std::string > SettingsGetPaths() {
	std::vector< std::string > defaultPaths;
	std::vector< std::string > userPaths =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "paths"));
	std::vector< std::string > userExcludedPaths =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "pathsexclude"));
	std::sort(userExcludedPaths.begin(), userExcludedPaths.end());
	std::vector< std::string > actualExcludedPaths = vintersect(defaultPaths, userExcludedPaths);
	std::vector< std::string > merged = vmerge(defaultPaths, userPaths);
	std::sort(merged.begin(), merged.end());
	return vexclude(merged, actualExcludedPaths);
}

std::vector< std::string > SettingsGetBlacklist() {
	std::vector< std::string > defaultBlacklist = vlowercase(defaultBlacklistVector());
	std::vector< std::string > userBlacklist =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "blacklist"));
	std::vector< std::string > userExcludedBlacklistEntries =
		vlowercase(regReadMultiString(HKEY_CURRENT_USER, "Software\\Mumble\\Mumble\\overlay", "blacklistexclude"));
	std::sort(defaultBlacklist.begin(), defaultBlacklist.end());
	std::sort(userExcludedBlacklistEntries.begin(), userExcludedBlacklistEntries.end());
	std::vector< std::string > actualExcludedPaths = vintersect(defaultBlacklist, userExcludedBlacklistEntries);
	std::vector< std::string > merged = vmerge(defaultBlacklist, userBlacklist);
	std::sort(merged.begin(), merged.end());
	return vexclude(merged, actualExcludedPaths);
}
