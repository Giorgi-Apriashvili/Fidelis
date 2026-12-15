#include "fidelis/core/thread_pool.hpp"

#include <algorithm>

namespace fidelis::core {

ThreadPool::ThreadPool(int num_threads) {
  const int hw = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
  num_threads_ = (num_threads > 0) ? num_threads : hw;
  workers_.reserve(static_cast<size_t>(std::max(0, num_threads_ - 1)));
  for (int i = 1; i < num_threads_; ++i) {
    workers_.emplace_back([this, i]() { worker_loop(i); });
  }
}

ThreadPool::~ThreadPool() {
  {
    std::scoped_lock lock(mtx_);
    stop_ = true;
  }
  cv_start_.notify_all();
  workers_.clear();
}

void ThreadPool::run_tasks(int worker_id) {
  while (true) {
    const int idx = next_idx_.fetch_add(1, std::memory_order_relaxed);
    if (idx >= cur_count_) break;
    try {
      (*cur_fn_)(idx, worker_id);
    } catch (...) {
      std::scoped_lock elock(err_mtx_);
      if (!first_err_) first_err_ = std::current_exception();
    }
  }
}

void ThreadPool::worker_loop(int worker_id) {
  uint64_t seen_gen = 0;
  while (true) {
    {
      std::unique_lock lock(mtx_);
      cv_start_.wait(lock, [&]() { return stop_ || generation_ != seen_gen; });
      if (stop_) return;
      seen_gen = generation_;
    }
    run_tasks(worker_id);
    {
      std::scoped_lock lock(mtx_);
      if (--active_workers_ == 0) cv_done_.notify_one();
    }
  }
}

void ThreadPool::parallel_for(int count,
                              const std::function<void(int task_idx, int worker_id)>& fn) {
  if (count <= 0) return;
  if (num_threads_ <= 1 || count == 1) {
    for (int i = 0; i < count; ++i) fn(i, 0);
    return;
  }

  first_err_ = nullptr;
  cur_fn_ = &fn;
  cur_count_ = count;
  next_idx_.store(0, std::memory_order_relaxed);

  {
    std::scoped_lock lock(mtx_);
    active_workers_ = num_threads_ - 1;
    ++generation_;
  }
  cv_start_.notify_all();

  // Caller participates as worker_id 0
  run_tasks(0);

  {
    std::unique_lock lock(mtx_);
    cv_done_.wait(lock, [&]() { return active_workers_ == 0; });
  }
  cur_fn_ = nullptr;
  if (first_err_) std::rethrow_exception(first_err_);
}

}  // namespace fidelis::core
