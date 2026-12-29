/* MPL 2.0 - platform/threads
 *
 * Реализация EventLoop и ThreadPool.
 */

#include "platform/threads/event_loop.hpp"

#include <algorithm>
#include <stdexcept>

namespace platform {

// --- EventLoop ---

EventLoop::TaskId EventLoop::PostTask(Callback aCallback) {
  if (!aCallback) {
    return 0;
  }
  TaskId id = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    id = next_task_id_++;
    macrotasks_.push_back(MacroTask{id, std::move(aCallback)});
  }
  cv_.notify_one();
  return id;
}

bool EventLoop::CancelTask(TaskId aId) {
  if (aId == 0) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(macrotasks_.begin(), macrotasks_.end(),
                         [aId](const MacroTask& t) { return t.id == aId; });
  if (it == macrotasks_.end()) {
    return false;
  }
  macrotasks_.erase(it);
  return true;
}

EventLoop::TimerId EventLoop::PostDelayedTask(std::chrono::milliseconds aDelay,
                                              Callback aCallback) {
  if (!aCallback) {
    return 0;
  }
  if (aDelay.count() < 0) {
    aDelay = std::chrono::milliseconds(0);
  }
  TimerId id = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    id = next_timer_id_++;
    const auto due = Clock::now() + aDelay;
    timers_.emplace(std::make_pair(due, id), TimerEntry{id, std::move(aCallback)});
  }
  cv_.notify_one();
  return id;
}

bool EventLoop::CancelTimer(TimerId aId) {
  if (aId == 0) {
    return false;
  }
  bool cancelled = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = timers_.begin(); it != timers_.end(); ++it) {
      if (it->second.id == aId) {
        timers_.erase(it);
        cancelled = true;
        break;
      }
    }
  }
  if (cancelled) {
    cv_.notify_all();
  }
  return cancelled;
}

size_t EventLoop::CancelAllTimers() {
  size_t count = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    count = timers_.size();
    timers_.clear();
  }
  if (count > 0) {
    cv_.notify_all();
  }
  return count;
}

void EventLoop::EnqueueMicrotask(Callback aCallback) {
  if (!aCallback) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    microtasks_.push_back(std::move(aCallback));
  }
  cv_.notify_one();
}

void EventLoop::DrainMicrotasksLocked(std::unique_lock<std::mutex>& aLock) {
  // Опустошает очередь микрозадач полностью, включая микрозадачи, поставленные
  // внутрь других микрозадач, как требует HTML-цикл событий.
  while (!microtasks_.empty()) {
    Callback cb = std::move(microtasks_.front());
    microtasks_.pop_front();
    aLock.unlock();
    if (cb) {
      cb();
    }
    aLock.lock();
  }
}

bool EventLoop::RunSingleStep(bool aWaitIfEmpty) {
  std::unique_lock<std::mutex> lock(mutex_);

  while (true) {
    if (stopped_) {
      // При остановке всё равно опустошаем уже накопленные микрозадачи,
      // если они есть, но новые макрозадачи не запускаем.
      if (!microtasks_.empty()) {
        DrainMicrotasksLocked(lock);
      }
      return false;
    }

    // 1. Приоритет готовым макрозадачам.
    if (!macrotasks_.empty()) {
      MacroTask task = std::move(macrotasks_.front());
      macrotasks_.pop_front();
      lock.unlock();
      if (task.callback) {
        task.callback();
      }
      lock.lock();
      DrainMicrotasksLocked(lock);
      return true;
    }

    // 2. Проверка готовых таймеров.
    if (!timers_.empty()) {
      const auto now = Clock::now();
      auto it = timers_.begin();
      if (it->first.first <= now) {
        TimerEntry entry = std::move(it->second);
        timers_.erase(it);
        lock.unlock();
        if (entry.callback) {
          entry.callback();
        }
        lock.lock();
        DrainMicrotasksLocked(lock);
        return true;
      }

      // Есть таймеры в будущем.
      if (!aWaitIfEmpty) {
        if (!microtasks_.empty()) {
          DrainMicrotasksLocked(lock);
          return true;
        }
        return false;
      }

      const auto due = it->first.first;
      cv_.wait_until(lock, due, [this, due]() {
        if (stopped_ || !macrotasks_.empty() || !microtasks_.empty()) {
          return true;
        }
        if (timers_.empty() || timers_.begin()->first.first <= Clock::now()) {
          return true;
        }
        return Clock::now() >= due;
      });
      continue;
    }

    // 3. Очередей нет: есть только микрозадачи.
    if (!microtasks_.empty()) {
      DrainMicrotasksLocked(lock);
      if (aWaitIfEmpty && !stopped_ && macrotasks_.empty() && timers_.empty() &&
          microtasks_.empty()) {
        return false;
      }
      return true;
    }

    // 4. Полностью пусто.
    if (!aWaitIfEmpty) {
      return false;
    }

    cv_.wait(lock, [this]() {
      return stopped_ || !macrotasks_.empty() || !microtasks_.empty() || !timers_.empty();
    });
  }
}

bool EventLoop::RunOnce() { return RunSingleStep(/*aWaitIfEmpty=*/true); }

size_t EventLoop::RunPending() {
  size_t executed = 0;

  // Снимаем границу для макрозадач и готовых таймеров: будут выполнены все,
  // чей срок уже наступил на момент проверки, но не будущие таймеры.
  while (RunSingleStep(/*aWaitIfEmpty=*/false)) {
    ++executed;
  }
  return executed;
}

size_t EventLoop::RunUntilIdle() {
  size_t executed = 0;
  while (true) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopped_) {
        break;
      }
      if (macrotasks_.empty() && microtasks_.empty() && timers_.empty()) {
        break;
      }
    }
    if (!RunSingleStep(/*aWaitIfEmpty=*/true)) {
      break;
    }
    ++executed;
  }
  return executed;
}

void EventLoop::Stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true;
  }
  cv_.notify_all();
}

void EventLoop::Reset() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = false;
    macrotasks_.clear();
    microtasks_.clear();
    timers_.clear();
  }
  cv_.notify_all();
}

bool EventLoop::IsStopped() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stopped_;
}

size_t EventLoop::PendingTaskCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return macrotasks_.size();
}

size_t EventLoop::MicrotaskCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return microtasks_.size();
}

size_t EventLoop::TimerCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return timers_.size();
}

bool EventLoop::HasAnyWork() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !macrotasks_.empty() || !microtasks_.empty() || !timers_.empty();
}

// --- ThreadPool ---

ThreadPool::ThreadPool(size_t aNumThreads) {
  if (aNumThreads == 0) {
    const unsigned hw = std::thread::hardware_concurrency();
    aNumThreads = hw > 0 ? static_cast<size_t>(hw) : 1;
  }
  workers_.reserve(aNumThreads);
  for (size_t i = 0; i < aNumThreads; ++i) {
    workers_.emplace_back([this]() { WorkerLoop(); });
  }
}

ThreadPool::~ThreadPool() { Shutdown(); }

void ThreadPool::WorkerLoop() {
  while (true) {
    std::function<void()> task;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [this]() { return stopping_ || !tasks_.empty(); });
      if (stopping_ && tasks_.empty()) {
        return;
      }
      task = std::move(tasks_.front());
      tasks_.pop();
    }
    pending_.fetch_sub(1, std::memory_order_relaxed);
    try {
      if (task) {
        task();
      }
    } catch (...) {
      // Исключения перехватываются внутри packaged_task; для голых функций
      // не позволяем потоку завершиться аварийно.
    }
  }
}

void ThreadPool::Shutdown() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) {
      return;
    }
    stopping_ = true;
  }
  cv_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  workers_.clear();
}

}  // namespace platform
