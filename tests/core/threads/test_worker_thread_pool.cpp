/**************************************************************************/
/*  test_worker_thread_pool.cpp                                           */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_worker_thread_pool)

#include "core/object/callable_mp.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"

namespace TestWorkerThreadPool {

static LocalVector<SafeNumeric<int>> counter;
static SafeFlag exit;

static void static_test(void *p_arg) {
	counter[(uint64_t)p_arg].increment();
	counter[0].add(2);
}
static void static_callable_test() {
	counter[0].sub(2);
}
TEST_CASE("[WorkerThreadPool] Process threads using individual tasks") {
	for (int iterations = 0; iterations < 500; iterations++) {
		const int count = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const bool low_priority = Math::rand() % 2;

		LocalVector<WorkerThreadPool::TaskID> tasks1;
		LocalVector<WorkerThreadPool::TaskID> tasks2;
		tasks1.resize(count);
		tasks2.resize(count);

		counter.clear();
		counter.resize(count);
		for (int i = 0; i < count; i++) {
			tasks1[i] = WorkerThreadPool::get_singleton()->add_native_task(static_test, (void *)(uintptr_t)i, low_priority);
			tasks2[i] = WorkerThreadPool::get_singleton()->add_task(callable_mp_static(static_callable_test), !low_priority);
		}
		for (int i = 0; i < count; i++) {
			WorkerThreadPool::get_singleton()->wait_for_task_completion(tasks1[i]);
			WorkerThreadPool::get_singleton()->wait_for_task_completion(tasks2[i]);
		}

		bool all_run_once = true;
		for (int i = 0; i < count; i++) {
			//Reduce number of check messages
			all_run_once &= counter[i].get() == 1;
		}
		CHECK(all_run_once);
	}
}

static void static_group_test(void *p_arg, uint32_t p_index) {
	counter[p_index].increment();
	counter[0].add((uintptr_t)p_arg);
}
static void static_callable_group_test(uint32_t p_index) {
	counter[p_index].increment();
	counter[0].sub(2);
}
TEST_CASE("[WorkerThreadPool] Process elements using group tasks") {
	for (int iterations = 0; iterations < 500; iterations++) {
		const int count = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const int tasks = Math::pow(2.0f, Math::random(0.0f, 5.0f));
		const bool low_priority = Math::rand() % 2;

		counter.clear();
		counter.resize(count);
		WorkerThreadPool::GroupID group1 = WorkerThreadPool::get_singleton()->add_native_group_task(static_group_test, (void *)2, count, tasks, !low_priority);
		WorkerThreadPool::GroupID group2 = WorkerThreadPool::get_singleton()->add_group_task(callable_mp_static(static_callable_group_test), count, tasks, low_priority);
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group1);
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group2);

		bool all_run_once = true;
		for (int i = 0; i < count; i++) {
			//Reduce number of check messages
			all_run_once &= counter[i].get() == 2;
		}
		CHECK(all_run_once);
	}
}

static void static_test_daemon(void *p_arg) {
	while (!exit.is_set()) {
		counter[0].add(1);
		WorkerThreadPool::get_singleton()->yield();
	}
}

static void static_busy_task(void *p_arg) {
	while (!exit.is_set()) {
		OS::get_singleton()->delay_usec(1);
	}
}

static void static_legit_task(void *p_arg) {
	*((bool *)p_arg) = counter[0].get() > 0;
	counter[1].add(1);
}

TEST_CASE("[WorkerThreadPool] Run a yielding daemon as the only hope for other tasks to run") {
	exit.clear();
	counter.clear();
	counter.resize(2);

	WorkerThreadPool::TaskID daemon_task_id = WorkerThreadPool::get_singleton()->add_native_task(static_test_daemon, nullptr, true);

	int num_threads = WorkerThreadPool::get_singleton()->get_thread_count();

	// Keep all the other threads busy.
	LocalVector<WorkerThreadPool::TaskID> task_ids;
	for (int i = 0; i < num_threads - 1; i++) {
		task_ids.push_back(WorkerThreadPool::get_singleton()->add_native_task(static_busy_task, nullptr, true));
	}

	LocalVector<bool> legit_task_needed_yield;
	int legit_tasks_count = num_threads * 4;
	legit_task_needed_yield.resize(legit_tasks_count);
	for (int i = 0; i < legit_tasks_count; i++) {
		legit_task_needed_yield[i] = false;
		task_ids.push_back(WorkerThreadPool::get_singleton()->add_native_task(static_legit_task, &legit_task_needed_yield[i], i >= legit_tasks_count / 2));
	}

	while (counter[1].get() != legit_tasks_count) {
		OS::get_singleton()->delay_usec(1);
	}

	exit.set();
	for (uint32_t i = 0; i < task_ids.size(); i++) {
		WorkerThreadPool::get_singleton()->wait_for_task_completion(task_ids[i]);
	}
	WorkerThreadPool::get_singleton()->notify_yield_over(daemon_task_id);
	WorkerThreadPool::get_singleton()->wait_for_task_completion(daemon_task_id);

	CHECK_MESSAGE(counter[0].get() > 0, "Daemon task should have looped at least once.");
	CHECK_MESSAGE(counter[1].get() == legit_tasks_count, "All legit tasks should have been able to run.");

	bool all_needed_yield = true;
	for (int i = 0; i < legit_tasks_count; i++) {
		if (!legit_task_needed_yield[i]) {
			all_needed_yield = false;
			break;
		}
	}
	CHECK_MESSAGE(all_needed_yield, "All legit tasks should have needed the daemon yielding to run.");
}

// RetroXR: the rendering server's thread (thread_model separate) runs as a pump task and must not take whatever is
// queued while it waits, but the one task it waits for may be queued with no other thread free to run it.
struct PumpWait {
	WorkerThreadPool *pool = nullptr;
	Thread::ID pump_thread = Thread::UNASSIGNED_ID;
	SafeNumeric<int> busy;
	SafeNumeric<int> awaited_runs;
	SafeNumeric<int> bystanders_on_pump;
	SafeFlag pump_started;
	SafeFlag pump_go;
	SafeFlag pump_done;
	SafeFlag release;
	LocalVector<WorkerThreadPool::TaskID> bystanders;
};
static PumpWait *pump_wait = nullptr;

static void static_pump_busy(void *p_arg) {
	pump_wait->busy.increment();
	while (!pump_wait->release.is_set()) {
		OS::get_singleton()->delay_usec(100);
	}
}

static void static_pump_bystander(void *p_arg) {
	if (Thread::get_caller_id() == pump_wait->pump_thread && !pump_wait->pump_done.is_set()) { // Its thread is any other once it ends.
		pump_wait->bystanders_on_pump.increment();
	}
}

static void static_pump_awaited_inner(void *p_arg) {
	pump_wait->awaited_runs.increment();
}

static void static_pump_awaited(void *p_arg) {
	// A task run from inside the pump's wait may itself wait.
	WorkerThreadPool::TaskID inner = pump_wait->pool->add_native_task(static_pump_awaited_inner, nullptr, true);
	pump_wait->pool->wait_for_task_completion(inner);
	pump_wait->awaited_runs.increment();
}

static void static_pump() {
	pump_wait->pump_thread = Thread::get_caller_id();
	pump_wait->pump_started.set();
	while (!pump_wait->pump_go.is_set()) {
		OS::get_singleton()->delay_usec(100);
	}
	// More than once: the first wait must leave the thread a pump thread. Both queues: only one low priority task at a
	// time gets out of the low priority one, and the bystander is it.
	for (int i = 0; i < 4; i++) {
		const bool high_priority = i % 2 == 0;
		pump_wait->bystanders.push_back(pump_wait->pool->add_native_task(static_pump_bystander, nullptr, high_priority));
		WorkerThreadPool::TaskID awaited = pump_wait->pool->add_native_task(static_pump_awaited, nullptr, high_priority);
		pump_wait->pool->wait_for_task_completion(awaited);
	}
	pump_wait->pump_done.set();
}

TEST_CASE("[WorkerThreadPool] A pump task waits for a queued task with every other thread blocked") {
	PumpWait state;
	WorkerThreadPool pool(false);
	pool.init(3);
	state.pool = &pool;
	pump_wait = &state;

	WorkerThreadPool::TaskID pump = pool.add_task(callable_mp_static(static_pump), true, "Pump", true);
	while (!state.pump_started.is_set()) {
		OS::get_singleton()->delay_usec(100);
	}
	WorkerThreadPool::TaskID blockers[2];
	for (WorkerThreadPool::TaskID &blocker : blockers) {
		blocker = pool.add_native_task(static_pump_busy, nullptr, true);
	}
	while (state.busy.get() < 2) {
		OS::get_singleton()->delay_usec(100);
	}
	state.pump_go.set();

	for (int i = 0; i < 5000 && !state.pump_done.is_set(); i++) {
		OS::get_singleton()->delay_usec(1000);
	}
	const bool done_while_blocked = state.pump_done.is_set();

	// Let everything end whatever happened, so that a failure is not a hang.
	state.release.set();
	pool.wait_for_task_completion(pump);
	for (WorkerThreadPool::TaskID blocker : blockers) {
		pool.wait_for_task_completion(blocker);
	}
	for (WorkerThreadPool::TaskID bystander : state.bystanders) {
		pool.wait_for_task_completion(bystander);
	}

	CHECK_MESSAGE(done_while_blocked, "The pump thread should have run the tasks it waited for itself.");
	CHECK(state.awaited_runs.get() == 8);
	CHECK_MESSAGE(state.bystanders_on_pump.get() == 0, "The pump thread should not have taken a task it did not wait for.");
	pump_wait = nullptr;
}

} // namespace TestWorkerThreadPool
