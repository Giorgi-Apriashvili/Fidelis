#pragma once

#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fidelis::core {

class ThreadPool {
 public:
  explicit ThreadPool(int num_threads = 0);
  ~ThreadPool();

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  [[nodiscard]] int num_threads() const noexcept { return num_threads_; }

  // Executes fn(task_idx, worker_id) for task_idx in [0, count), worker_id in [0, num_threads).
  void parallel_for(int count, const std::function<void(int task_idx, int worker_id)>& fn);

 private:
  void worker_loop(int worker_id);
  void run_tasks(int worker_id);

  int num_threads_ = 1;
  std::vector<std::jthread> workers_;

  std::mutex mtx_;
  std::condition_variable cv_start_;
  std::condition_variable cv_done_;
  bool stop_ = false;
  uint64_t generation_ = 0;
  int active_workers_ = 0;

  const std::function<void(int, int)>* cur_fn_ = nullptr;
  int cur_count_ = 0;
  std::atomic<int> next_idx_{0};

  std::mutex err_mtx_;
  std::exception_ptr first_err_;
};

}  // namespace fidelis::core
