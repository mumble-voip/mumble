// Copyright The Mumble Developers. All rights reserved.
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file at the root of the
// Mumble source tree or at <https://www.mumble.info/LICENSE>.

#ifndef MUMBLE_MUMBLE_LOGTHROTTLE_H_
#define MUMBLE_MUMBLE_LOGTHROTTLE_H_

#include <atomic>

/**
 * Limits how often a repeating event is logged: the first occurrence is logged and after that
 * only every interval-th one. Can be used from several threads.
 */
class LogThrottle {
public:
	explicit LogThrottle(unsigned int interval) : m_interval(interval) {}

	/**
	 * Counts an occurrence of the event.
	 *
	 * @returns Whether this occurrence should be logged
	 */
	bool count() {
		const unsigned int occurrences = ++m_occurrences;
		return occurrences == 1 || occurrences % m_interval == 0;
	}

	/**
	 * @returns The number of occurrences since the last reset
	 */
	unsigned int occurrences() const { return m_occurrences; }

	/**
	 * Starts counting from zero again.
	 *
	 * @returns The number of occurrences before the reset
	 */
	unsigned int reset() { return m_occurrences.exchange(0); }

private:
	const unsigned int m_interval;
	std::atomic< unsigned int > m_occurrences{ 0 };
};

#endif // MUMBLE_MUMBLE_LOGTHROTTLE_H_
