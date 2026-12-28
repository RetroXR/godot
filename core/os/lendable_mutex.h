/**************************************************************************/
/*  lendable_mutex.h                                                      */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "core/string/ustring.h"
#include "core/templates/local_vector.h"

// RetroXR: a lock its holder can go on waiting under.
//
// Compiling a script holds the script cache's lock, and a preload() in it can wait for a load that another thread does.
// That thread stops at the same lock as soon as its file names a script, and each waited for the other for good: the
// room's restore, stuck on its first objects. Letting go of the lock for the length of the wait ends that, but shows any
// other thread that asks a script that is half compiled.
//
// So the lock goes to nobody but the thread the holder is waiting for, however many others stand between the two, and it
// comes back as that thread lets go of it. Such a thread does what the holder would have done itself had it run the load,
// so it may see what the holder sees.
//
// - ThreadWork: the calling thread performs a piece of work (a load, a pool task) for as long as the object lives. A load
//   gives its path, which has to stay where it is until then.
// - ThreadWait: the calling thread waits for one.
// - LendableMutex: the lock. Recursive.

#ifdef THREADS_ENABLED

#ifdef MINGW_ENABLED
#define MINGW_STDTHREAD_REDUNDANCY_WARNING
#include <thirdparty/mingw-std-threads/mingw.condition_variable.h>
#else
#include <condition_variable>
#endif

class LendableMutex;

class ThreadWork {
	friend class ThreadWait;

	static thread_local const ThreadWork *current;
	static thread_local uint32_t loads;

	const void *work = nullptr;
	const ThreadWork *outer = nullptr;
	const String *load_path = nullptr;

	static bool _includes(const ThreadWork *p_innermost, const void *p_work);

public:
	static bool caller_is_loading() { return loads > 0; }

	ThreadWork(const void *p_work, const String *p_load_path = nullptr);
	~ThreadWork();
	ThreadWork(const ThreadWork &) = delete;
	void operator=(const ThreadWork &) = delete;
};

class ThreadWait {
	friend class LendableMutex;

	static BinaryMutex list_mutex; // Taken last, after any other.
	static ThreadWait *first;
	static uint64_t last_pass;
	static thread_local uint32_t caller_level;

	ThreadWait *next = nullptr;
	ThreadWait *prev = nullptr;
	Thread::ID thread_id = Thread::UNASSIGNED_ID;
	uint32_t level = 0; // How many waits deep the thread is, this one included.
	const void *awaited = nullptr;
	const ThreadWork *performing = nullptr; // What the thread is in the middle of. It stays as it is until the wait is over.
	uint64_t pass = 0;
	bool active = false;
	bool can_take_over = false;
	bool elsewhere = false; // At work on something else for now, not looking at what it waits for.

	const LendableMutex *lent = nullptr; // Until it is back.
	uint64_t loan_id = 0;
	const void *lent_for = nullptr; // What the borrower was in the middle of. It is not done before the lock is back.

	bool _leads_to(const ThreadWork *p_performing);
	static void _loan_is_back(uint64_t p_loan_id);
	static bool _lend_to_caller(Thread::ID p_holder, uint32_t p_holder_level, const LendableMutex *p_mutex, uint64_t p_loan_id);

public:
	static const uint64_t LONG_WAIT_MSEC = 15000;

	// What every waiting thread waits for and is in the middle of, for the log.
	static String describe_all();

	// Whether threads wait for each other in a ring and the caller, of those that can do the awaited work themselves, is
	// the one to do so. The wait counts as over once this says so. Every wait that can take over has to go on asking: a
	// thread that does something else meanwhile says so (set_elsewhere()), or the others leave the ring to it.
	bool is_to_break_ring();
	void set_elsewhere(bool p_elsewhere);

	// Returns once whatever was lent meanwhile is back. Call it with no lock held that the borrower could need.
	void end();

	ThreadWait(const void *p_work, bool p_can_take_over = false);
	~ThreadWait() { end(); }
	ThreadWait(const ThreadWait &) = delete;
	void operator=(const ThreadWait &) = delete;
};

class LendableMutex {
	friend class ThreadWait;

	using Guard = THREADING_NAMESPACE::unique_lock<THREADING_NAMESPACE::mutex>;

	struct Loan {
		uint64_t id = 0;
		Thread::ID lender = Thread::UNASSIGNED_ID;
		Thread::ID borrower = Thread::UNASSIGNED_ID;
		LocalVector<uint32_t> levels;
	};

	mutable THREADING_NAMESPACE::mutex state;
	mutable THREADING_NAMESPACE::condition_variable changed;
	mutable Thread::ID holder = Thread::UNASSIGNED_ID;
	mutable LocalVector<uint32_t> levels; // One for each lock() of the holder's: how many waits deep it was then.
	mutable LocalVector<Loan> loans;
	mutable uint64_t last_loan_id = 0;
	mutable uint32_t threads_waiting = 0;

	static thread_local uint32_t held_by_caller;

	void _wait_for_change(Guard &p_guard) const;
	bool _borrow(Thread::ID p_caller) const;
	void _take_back(uint64_t p_loan_id) const;

public:
	static bool caller_holds_any() { return held_by_caller > 0; }

	void lock() const;
	void unlock() const;
};

template <>
class [[nodiscard]] MutexLock<LendableMutex> {
	const LendableMutex &mutex;

public:
	explicit MutexLock(const LendableMutex &p_mutex) :
			mutex(p_mutex) {
		mutex.lock();
	}
	~MutexLock() { mutex.unlock(); }

	_ALWAYS_INLINE_ void temp_relock() const { mutex.lock(); }
	_ALWAYS_INLINE_ void temp_unlock() const { mutex.unlock(); }
};

#else // No threads.

class ThreadWork {
public:
	static bool caller_is_loading() { return false; }

	ThreadWork(const void *p_work, const String *p_load_path = nullptr) {}
};

class ThreadWait {
public:
	static const uint64_t LONG_WAIT_MSEC = 15000;

	static String describe_all() { return String(); }

	bool is_to_break_ring() { return false; }
	void set_elsewhere(bool p_elsewhere) {}
	void end() {}

	ThreadWait(const void *p_work, bool p_can_take_over = false) {}
};

class LendableMutex {
public:
	static bool caller_holds_any() { return false; }

	void lock() const {}
	void unlock() const {}
};

template <>
class [[nodiscard]] MutexLock<LendableMutex> {
public:
	explicit MutexLock(const LendableMutex &p_mutex) {}

	void temp_relock() const {}
	void temp_unlock() const {}
};

#endif // THREADS_ENABLED
