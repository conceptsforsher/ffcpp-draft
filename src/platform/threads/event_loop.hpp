/* MPL 2.0 - platform/threads
 *
 * Потокобезопасный цикл событий (EventLoop) и пул работоспособных потоков
 * (ThreadPool). EventLoop поддерживает макрозадачи, отложенные таймеры с
 * отменой и очередь микрозадач, опустошаемую после каждой макрозадачи.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace platform {

class EventLoop {
 public:
  using Clock = std::chrono::steady_clock;
  using TaskId = uint64_t;
  using TimerId = uint64_t;
  using Callback = std::function<void()>;

  EventLoop() = default;
  ~EventLoop() = default;

  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  // --- Постановка задач ---

  // Добавляет макрозадачу в очередь; возвращает уникальный идентификатор задачи.
  TaskId PostTask(Callback aCallback);

  // Отменяет макрозадачу, если она ещё не была выполнена.
  bool CancelTask(TaskId aId);

  // Планирует выполнение callback по истечении задержки (включая 0).
  TimerId PostDelayedTask(std::chrono::milliseconds aDelay, Callback aCallback);

  // Отменяет таймер по идентификатору. Возвращает true, если таймер найден и удалён.
  bool CancelTimer(TimerId aId);

  // Отменяет все ожидающие таймеры.
  size_t CancelAllTimers();

  // Добавляет микрозадачу, которая будет выполнена после текущей макрозадачи
  // (или немедленно при следующем опустошении очереди микрозадач).
  void EnqueueMicrotask(Callback aCallback);

  // --- Исполнение цикла ---

  // Выполняет одну макрозадачу (или первый готовый таймер), затем опустошает
  // всю очередь микрозадач. Блокируется до появления задачи/наступления таймера
  // или до остановки цикла. Возвращает false, если цикл остановлен без работы.
  bool RunOnce();

  // Выполняет все текущие готовые макрозадачи и таймеры с наступившим сроком
  // (и опустошает микрозадачи после каждой). Не ждёт будущих таймеров.
  // Возвращает число выполненных макрозадач/таймеров.
  size_t RunPending();

  // Прокручивает цикл до полного исчерпания макрозадач, микрозадач и таймеров
  // (при необходимости дожидаясь ближайшего будущего таймера), либо до Stop().
  // Возвращает общее число выполненных макрозадач/таймеров.
  size_t RunUntilIdle();

  // Устанавливает флаг остановки; прерывает ожидание в RunOnce/RunUntilIdle.
  void Stop();

  // Сбрасывает флаг остановки, очереди и все таймеры.
  void Reset();

  // --- Интроспекция ---

  bool IsStopped() const;
  size_t PendingTaskCount() const;
  size_t MicrotaskCount() const;
  size_t TimerCount() const;
  bool HasAnyWork() const;

 private:
  struct MacroTask {
    TaskId id = 0;
    Callback callback;
  };

  struct TimerEntry {
    TimerId id = 0;
    Callback callback;
  };

  bool RunSingleStep(bool aWaitIfEmpty);
  void DrainMicrotasksLocked(std::unique_lock<std::mutex>& aLock);

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<MacroTask> macrotasks_;
  std::deque<Callback> microtasks_;
  std::map<std::pair<Clock::time_point, TimerId>, TimerEntry> timers_;
  TaskId next_task_id_ = 1;
  TimerId next_timer_id_ = 1;
  bool stopped_ = false;
};

class ThreadPool {
 public:
  explicit ThreadPool(size_t aNumThreads = 0);
  ~ThreadPool();

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  // Отправляет функцию в пул; возвращает future с результатом выполнения.
  template <typename Fn, typename... Args>
  auto Submit(Fn&& aFn, Args&&... aArgs)
      -> std::future<std::invoke_result_t<std::decay_t<Fn>, std::decay_t<Args>...>> {
    using ReturnType = std::invoke_result_t<std::decay_t<Fn>, std::decay_t<Args>...>;

    auto task = std::make_shared<std::packaged_task<ReturnType()>>(
        [fn = std::forward<Fn>(aFn),
         ... args = std::forward<Args>(aArgs)]() mutable -> ReturnType {
          return std::invoke(std::move(fn), std::move(args)...);
        });
    std::future<ReturnType> result = task->get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) {
        throw std::runtime_error("ThreadPool is stopped");
      }
      pending_.fetch_add(1, std::memory_order_relaxed);
      tasks_.emplace([task = std::move(task)]() { (*task)(); });
    }
    cv_.notify_one();
    return result;
  }

  // Завершает приём новых задач, дожидается выполнения уже поставленных и
  // корректно присоединяет все потоки.
  void Shutdown();

  size_t ThreadCount() const noexcept { return workers_.size(); }
  size_t PendingCount() const noexcept { return pending_.load(std::memory_order_relaxed); }

 private:
  void WorkerLoop();

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::queue<std::function<void()>> tasks_;
  std::vector<std::thread> workers_;
  bool stopping_ = false;
  std::atomic<size_t> pending_{0};
};

}  // namespace platform
