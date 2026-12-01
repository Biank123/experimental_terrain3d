// A few threads that share the work of a loop. Engine-free.
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sc {

class SmallPool {
public:
	explicit SmallPool(int p_threads) { // besides the caller's
		for (int k = 0; k < p_threads; k++) threads.emplace_back([this] { loop(); });
	}
	~SmallPool() {
		{
			std::lock_guard<std::mutex> lock(mutex);
			stop = true;
		}
		wake.notify_all();
		for (std::thread &t : threads) t.join();
	}
	SmallPool(const SmallPool &) = delete;
	SmallPool &operator=(const SmallPool &) = delete;

	// p_do(from, to) over 0 .. p_count, p_chunk at a time, on all threads; returns when all is done.
	void run(int p_count, int p_chunk, const std::function<void(int, int)> &p_do) {
		if (p_count <= 2 * p_chunk || threads.empty()) {
			if (p_count > 0) p_do(0, p_count);
			return;
		}
		{
			std::lock_guard<std::mutex> lock(mutex);
			job = &p_do;
			count = p_count;
			chunk = p_chunk;
			next.store(0);
			busy = (int)threads.size();
			round++;
		}
		wake.notify_all();
		work();
		std::unique_lock<std::mutex> lock(mutex);
		done.wait(lock, [this] { return busy == 0; });
		job = nullptr;
	}

private:
	std::vector<std::thread> threads;
	std::mutex mutex;
	std::condition_variable wake, done;
	const std::function<void(int, int)> *job = nullptr;
	int count = 0, chunk = 1, busy = 0;
	unsigned round = 0;
	std::atomic<int> next{ 0 };
	bool stop = false;

	void work() {
		for (int a = next.fetch_add(chunk); a < count; a = next.fetch_add(chunk)) (*job)(a, std::min(count, a + chunk));
	}
	void loop() {
		unsigned seen = 0;
		std::unique_lock<std::mutex> lock(mutex);
		for (;;) {
			wake.wait(lock, [&] { return stop || round != seen; });
			if (stop) return;
			seen = round;
			lock.unlock();
			work();
			lock.lock();
			if (--busy == 0) done.notify_one();
		}
	}
};

} // namespace sc
