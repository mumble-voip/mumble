// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#ifndef MUMBLE_UTIL_H_
#define MUMBLE_UTIL_H_

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

/// Returns true if |path| is an absolute path.
/// Returns false if |path| is not an absolute path.
static inline bool isAbsPath(const std::string &path) {
	return path.find("\\") != std::string::npos;
}

/// Convert the string |s| to lowercase and return it.
/// Uses Unicode-aware case mapping on Windows so non-ASCII UTF-8 characters
/// (e.g. Ä, è) are folded correctly instead of being left untouched by bytewise tolower.
static inline std::string slowercase(std::string s) {
#ifdef Q_OS_WIN
	int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast< int >(s.size()), nullptr, 0);
	if (need > 0) {
		std::wstring w(static_cast< size_t >(need), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast< int >(s.size()), &w[0], need);
		CharLowerBuffW(&w[0], static_cast< DWORD >(w.size()));
		int need2 = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast< int >(w.size()), nullptr, 0, nullptr, nullptr);
		if (need2 > 0) {
			std::string out(static_cast< size_t >(need2), '\0');
			WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast< int >(w.size()), &out[0], need2, nullptr, nullptr);
			return out;
		}
	}
	return s;
#else
	std::transform(s.begin(), s.end(), s.begin(), tolower);
	return s;
#endif
}

/// Convert all entries of |vec| to lowercase and return the resulting vector.
static inline std::vector< std::string > vlowercase(std::vector< std::string > vec) {
	std::transform(vec.begin(), vec.end(), vec.begin(), slowercase);
	return vec;
}

/// Merge |v1| and |v2| and return the result.
template< typename T > static inline std::vector< T > vmerge(std::vector< T > v1, const std::vector< T > &v2) {
	v1.insert(v1.end(), v2.begin(), v2.end());
	return v1;
}

/// Filter out all entries of |vremove| from |v| and return the result.
template< typename T >
static inline std::vector< T > vexclude(const std::vector< T > &v, const std::vector< T > &vremove) {
	std::vector< T > out;
	std::set_difference(v.begin(), v.end(), vremove.begin(), vremove.end(), std::inserter(out, out.begin()));
	return out;
}

/// Find the intersection between |v1| and |v2| and return the result.
template< typename T >
static inline std::vector< T > vintersect(const std::vector< T > &v1, const std::vector< T > &v2) {
	std::vector< T > out;
	std::set_intersection(v1.begin(), v1.end(), v2.begin(), v2.end(), std::inserter(out, out.begin()));
	return out;
}

#endif
