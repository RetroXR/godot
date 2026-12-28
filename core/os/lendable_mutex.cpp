/**************************************************************************/
/*  lendable_mutex.cpp                                                    */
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

#include "lendable_mutex.h"

#include "core/os/os.h"
#include "core/string/print_string.h"
#include "core/variant/variant.h"

#ifdef THREADS_ENABLED

#include <chrono>

thread_local const ThreadWork *ThreadWork::current = nullptr;
thread_local uint32_t ThreadWork::loads = 0;

BinaryMutex ThreadWait::list_mutex;
ThreadWait *ThreadWait::first = nullptr;
uint64_t ThreadWait::last_pass = 0;
thread_local uint32_t ThreadWait::caller_level = 0;

thread_local uint32_t LendableMutex::held_by_caller = 0;

bool ThreadWork::_includes(const ThreadWork *p_innermost, const void *p_work) {
	for (const ThreadWork *E = p_innermost; E; E = E->outer) {
		if (E->work == p_work) {
			return true;
		}
	}
	return false;
}

ThreadWork::ThreadWork(const void *p_work, const String *p_load_path) {
	work = p_work;
	load_path = p_load_path;
	outer = current;
	current = this;
	if (load_path) {
		loads++;
	}
}

ThreadWork::~ThreadWork() {
	current = outer;
	if (load_path) {
		loads--;
	}
}

ThreadWait::ThreadWait(const void *p_work, bool p_can_take_over) {
	awaited = p_work;
	can_take_over = p_can_take_over;
	thread_id = Thread::get_caller_id();
	performing = ThreadWork::current;
	level = ++caller_level;
	active = true;

	MutexLock lock(list_mutex);
	next = first;
	if (first) {
		first->prev = this;
	}
	first = this;
}

void ThreadWait::end() {
	if (!active) {
		return;
	}
	active = false;

	while (true) {
		const LendableMutex *lent_mutex = nullptr;
		uint64_t id = 0;
		{
			MutexLock lock(list_mutex);
			lent_mutex = lent;
			id = loan_id;
			if (!lent_mutex) {
				// Nobody borrows through this wait from here on.
				if (prev) {
					prev->next = next;
				} else {
					first = next;
				}
				if (next) {
					next->prev = prev;
				}
				break;
			}
			awaited = lent_for; // What it waited for is done, by whichever thread. From here on it waits for the borrower.
		}
		// Still in the list: the borrower may come to wait for what this thread is in the middle of, and that is a ring.
		lent_mutex->_take_back(id);
	}

	caller_level--;
}

void ThreadWait::set_elsewhere(bool p_elsewhere) {
	MutexLock lock(list_mutex);
	elsewhere = p_elsewhere;
}

// Whether the awaited work cannot be over before a thread that is in the middle of `p_performing` goes on.
bool ThreadWait::_leads_to(const ThreadWork *p_performing) {
	if (ThreadWork::_includes(p_performing, awaited)) {
		return true;
	}
	pass = last_pass; // Been here: threads waiting for each other in a ring end the search too.
	for (ThreadWait *E = first; E; E = E->next) {
		if (E->pass != last_pass && ThreadWork::_includes(E->performing, awaited) && E->_leads_to(p_performing)) {
			return true;
		}
	}
	return false;
}

String ThreadWait::describe_all() {
	MutexLock lock(list_mutex);

	String text;
	for (const ThreadWait *E = first; E; E = E->next) {
		String waits_for = "a task";
		for (const ThreadWait *F = first; F; F = F->next) {
			for (const ThreadWork *W = F->performing; W; W = W->outer) {
				if (W->work == E->awaited && W->load_path) {
					waits_for = vformat("'%s' (thread %d)", *W->load_path, F->thread_id);
				}
			}
		}
		text += vformat("\n  thread %d%s waits for %s%s, in the middle of:", E->thread_id, E->thread_id == Thread::get_main_id() ? " (main)" : "", waits_for, E->lent ? ", its lock lent" : "");
		for (const ThreadWork *W = E->performing; W; W = W->outer) {
			text += W->load_path ? vformat(" '%s'", *W->load_path) : String(" a task");
		}
	}
	return text;
}

// The one whose lock is lent stays out of it: to go on it needs the lock back, and the borrower may be in the same ring.
bool ThreadWait::is_to_break_ring() {
	MutexLock lock(list_mutex);

	if (lent) {
		return false;
	}
	last_pass++;
	if (!_leads_to(performing)) {
		return false;
	}
	for (ThreadWait *E = first; E; E = E->next) {
		if (!E->can_take_over || E->elsewhere || E->lent || E->thread_id >= thread_id) {
			continue;
		}
		last_pass++;
		if (!_leads_to(E->performing)) {
			continue;
		}
		last_pass++;
		if (E->_leads_to(performing)) {
			return false; // In the same ring, and it comes first.
		}
	}
	awaited = nullptr; // So that nobody else does it too before this wait has ended.
	return true;
}

void ThreadWait::_loan_is_back(uint64_t p_loan_id) {
	MutexLock lock(list_mutex);
	for (ThreadWait *E = first; E; E = E->next) {
		if (E->lent && E->loan_id == p_loan_id) {
			E->lent = nullptr;
			break;
		}
	}
}

bool ThreadWait::_lend_to_caller(Thread::ID p_holder, uint32_t p_holder_level, const LendableMutex *p_mutex, uint64_t p_loan_id) {
	MutexLock lock(list_mutex);

	// The wait the holder came to right after it took the lock. With none, it is at work on what the lock guards.
	ThreadWait *outermost = nullptr;
	for (ThreadWait *E = first; E; E = E->next) {
		if (E->thread_id == p_holder && E->level == p_holder_level + 1) {
			outermost = E;
			break;
		}
	}
	if (!outermost) {
		return false;
	}

	last_pass++;
	for (ThreadWait *E = first; E; E = E->next) {
		if (E->thread_id == p_holder && E->level > p_holder_level && E->pass != last_pass && E->_leads_to(ThreadWork::current)) {
			outermost->lent = p_mutex;
			outermost->loan_id = p_loan_id;
			outermost->lent_for = ThreadWork::current->work;
			return true;
		}
	}
	return false;
}

void LendableMutex::_wait_for_change(Guard &p_guard) const {
	// Nothing tells a thread that the holder has come to wait for it, so it looks.
	threads_waiting++;
	changed.wait_for(p_guard, std::chrono::milliseconds(1));
	threads_waiting--;
}

bool LendableMutex::_borrow(Thread::ID p_caller) const {
	const uint64_t id = last_loan_id + 1;
	if (!ThreadWait::_lend_to_caller(holder, levels[levels.size() - 1], this, id)) {
		return false;
	}
	last_loan_id = id;

	Loan loan;
	loan.id = id;
	loan.lender = holder;
	loan.borrower = p_caller;
	loan.levels = levels;
	loans.push_back(loan);

	holder = p_caller;
	levels.clear();
	return true;
}

void LendableMutex::_take_back(uint64_t p_loan_id) const {
	uint64_t waiting_since = OS::get_singleton()->get_ticks_msec();
	Guard guard(state);
	while (true) {
		bool is_out = false;
		for (const Loan &loan : loans) {
			is_out = is_out || loan.id == p_loan_id;
		}
		if (!is_out) {
			return;
		}
		_wait_for_change(guard);

		if (waiting_since != 0 && OS::get_singleton()->get_ticks_msec() > waiting_since + ThreadWait::LONG_WAIT_MSEC) {
			waiting_since = 0; // Said once.
			const Thread::ID held_by = holder;
			guard.unlock();
			print_line(vformat("[ScriptLock] thread %d has waited %d s for thread %d to give the script lock back.%s", Thread::get_caller_id(), ThreadWait::LONG_WAIT_MSEC / 1000, held_by, ThreadWait::describe_all()));
			guard.lock();
		}
	}
}

void LendableMutex::lock() const {
	const Thread::ID caller = Thread::get_caller_id();
	uint64_t borrowed = 0;
	uint64_t waiting_since = 0;
	bool said = false;
	{
		Guard guard(state);
		while (holder != caller) {
			if (holder == Thread::UNASSIGNED_ID) {
				holder = caller;
			} else if (_borrow(caller)) {
				borrowed = last_loan_id;
			} else {
				_wait_for_change(guard);

				const uint64_t now = OS::get_singleton()->get_ticks_msec();
				if (waiting_since == 0) {
					waiting_since = now;
				} else if (!said && now - waiting_since > ThreadWait::LONG_WAIT_MSEC) {
					said = true;
					const Thread::ID held_by = holder;
					guard.unlock();
					print_line(vformat("[ScriptLock] thread %d has waited %d s for thread %d to let go of the script lock.%s", caller, ThreadWait::LONG_WAIT_MSEC / 1000, held_by, ThreadWait::describe_all()));
					guard.lock();
				}
			}
		}
		levels.push_back(ThreadWait::caller_level);
	}
	held_by_caller++;

	if (borrowed == 1) {
		print_line("[ScriptLock] lent to the thread its holder was waiting for: without that both would have hung. Said once a run.");
	} else if (borrowed) {
		print_verbose(vformat("[ScriptLock] lent to the thread its holder was waiting for (%d times now).", borrowed));
	}
}

void LendableMutex::unlock() const {
	held_by_caller--;

	Guard guard(state);
	DEV_ASSERT(holder == Thread::get_caller_id() && !levels.is_empty());
	levels.resize(levels.size() - 1);
	if (!levels.is_empty()) {
		return;
	}

	const Thread::ID caller = holder;
	holder = Thread::UNASSIGNED_ID;
	for (int64_t i = (int64_t)loans.size() - 1; i >= 0; i--) {
		if (loans[i].borrower == caller) {
			holder = loans[i].lender;
			levels = loans[i].levels;
			ThreadWait::_loan_is_back(loans[i].id);
			loans.remove_at(i);
			break;
		}
	}
	if (threads_waiting) {
		changed.notify_all();
	}
}

#endif // THREADS_ENABLED
