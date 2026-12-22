// Copyright 2019 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "base/task/thread_pool.h"

#include <utility>
#include <vector>

#include "base/check.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/scoped_set_task_priority_for_current_thread.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool/thread_pool_impl.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/post_task_and_reply_impl.h"
#include "build/build_config.h"

namespace base {

namespace {

internal::ThreadPoolImpl* GetThreadPoolImpl() {
  auto* instance = ThreadPoolInstance::Get();
  DCHECK(instance)
      << "No threadpool instance for this process. See the 'Prerequisite' "
         "section of base/task/thread_pool.h.\n"
         "Hint: if this is in a unit test, you're likely merely missing a "
         "base::test::TaskEnvironment member in your fixture (or your fixture "
         "is using a base::test::SingleThreadTaskEnvironment and now needs a "
         "full base::test::TaskEnvironment).\n";
  return static_cast<internal::ThreadPoolImpl*>(instance);
}

#if BUILDFLAG(IS_ASMJS)

// See ThreadPool::SetSingleThreadRunner(). One runner in posting order is a
// stricter ordering than any pool runner promises, so every kind of runner
// the pool hands out is the same thing here.
struct QueuedPoolTask {
  Location from_here;
  OnceClosure task;
  TimeDelta delay;
};

scoped_refptr<SingleThreadTaskRunner>& SingleThreadRunner() {
  static NoDestructor<scoped_refptr<SingleThreadTaskRunner>> runner;
  return *runner;
}

std::vector<QueuedPoolTask>& QueuedPoolTasks() {
  static NoDestructor<std::vector<QueuedPoolTask>> tasks;
  return *tasks;
}

bool PostToSingleThread(const Location& from_here,
                        OnceClosure task,
                        TimeDelta delay) {
  if (auto& runner = SingleThreadRunner()) {
    return runner->PostDelayedTask(from_here, std::move(task), delay);
  }
  QueuedPoolTasks().push_back({from_here, std::move(task), delay});
  return true;
}

class SingleThreadPoolRunner final : public SingleThreadTaskRunner {
 public:
  SingleThreadPoolRunner() = default;

  bool PostDelayedTask(const Location& from_here,
                       OnceClosure task,
                       TimeDelta delay) override {
    return PostToSingleThread(from_here, std::move(task), delay);
  }
  bool PostNonNestableDelayedTask(const Location& from_here,
                                  OnceClosure task,
                                  TimeDelta delay) override {
    return PostToSingleThread(from_here, std::move(task), delay);
  }
  bool RunsTasksInCurrentSequence() const override { return true; }

 private:
  ~SingleThreadPoolRunner() override = default;
};

class UpdateablePoolRunner final : public UpdateableSequencedTaskRunner {
 public:
  UpdateablePoolRunner() = default;

  bool PostDelayedTask(const Location& from_here,
                       OnceClosure task,
                       TimeDelta delay) override {
    return PostToSingleThread(from_here, std::move(task), delay);
  }
  bool PostNonNestableDelayedTask(const Location& from_here,
                                  OnceClosure task,
                                  TimeDelta delay) override {
    return PostToSingleThread(from_here, std::move(task), delay);
  }
  bool RunsTasksInCurrentSequence() const override { return true; }
  void UpdatePriority(TaskPriority priority) override {}

 private:
  ~UpdateablePoolRunner() override = default;
};

#endif  // BUILDFLAG(IS_ASMJS)

}  // namespace

#if BUILDFLAG(IS_ASMJS)
// static
void ThreadPool::SetSingleThreadRunner(
    scoped_refptr<SingleThreadTaskRunner> runner) {
  SingleThreadRunner() = std::move(runner);
  if (!SingleThreadRunner()) {
    return;
  }
  for (QueuedPoolTask& pending : std::exchange(QueuedPoolTasks(), {})) {
    SingleThreadRunner()->PostDelayedTask(
        pending.from_here, std::move(pending.task), pending.delay);
  }
}
#endif  // BUILDFLAG(IS_ASMJS)

// static
bool ThreadPool::PostTask(const Location& from_here, OnceClosure task) {
  return ThreadPool::PostDelayedTask(from_here, std::move(task), TimeDelta());
}

// static
bool ThreadPool::PostDelayedTask(const Location& from_here,
                                 OnceClosure task,
                                 TimeDelta delay) {
  return ThreadPool::PostDelayedTask(from_here, {}, std::move(task), delay);
}

// static
bool ThreadPool::PostTaskAndReply(const Location& from_here,
                                  OnceClosure task,
                                  OnceClosure reply) {
  return ThreadPool::PostTaskAndReply(from_here, {}, std::move(task),
                                      std::move(reply));
}

// static
bool ThreadPool::PostTask(const Location& from_here,
                          const TaskTraits& traits,
                          OnceClosure task) {
  return ThreadPool::PostDelayedTask(from_here, traits, std::move(task),
                                     TimeDelta());
}

// static
bool ThreadPool::PostDelayedTask(const Location& from_here,
                                 const TaskTraits& traits,
                                 OnceClosure task,
                                 TimeDelta delay) {
#if BUILDFLAG(IS_ASMJS)
  return PostToSingleThread(from_here, std::move(task), delay);
#else
  return GetThreadPoolImpl()->PostDelayedTask(from_here, traits,
                                              std::move(task), delay);
#endif
}

// static
bool ThreadPool::PostTaskAndReply(const Location& from_here,
                                  const TaskTraits& traits,
                                  OnceClosure task,
                                  OnceClosure reply) {
  return internal::PostTaskAndReplyImpl(
      [&traits](const Location& location, OnceClosure task) {
        return ThreadPool::PostTask(location, traits, std::move(task));
      },
      from_here, std::move(task), std::move(reply));
}

// static
scoped_refptr<TaskRunner> ThreadPool::CreateTaskRunner(
    const TaskTraits& traits) {
#if BUILDFLAG(IS_ASMJS)
  return MakeRefCounted<SingleThreadPoolRunner>();
#else
  return GetThreadPoolImpl()->CreateTaskRunner(traits);
#endif
}

// static
scoped_refptr<SequencedTaskRunner> ThreadPool::CreateSequencedTaskRunner(
    const TaskTraits& traits) {
#if BUILDFLAG(IS_ASMJS)
  return MakeRefCounted<SingleThreadPoolRunner>();
#else
  return GetThreadPoolImpl()->CreateSequencedTaskRunner(traits);
#endif
}

// static
scoped_refptr<UpdateableSequencedTaskRunner>
ThreadPool::CreateUpdateableSequencedTaskRunner(const TaskTraits& traits) {
#if BUILDFLAG(IS_ASMJS)
  return MakeRefCounted<UpdateablePoolRunner>();
#else
  return GetThreadPoolImpl()->CreateUpdateableSequencedTaskRunner(traits);
#endif
}

// static
scoped_refptr<SingleThreadTaskRunner> ThreadPool::CreateSingleThreadTaskRunner(
    const TaskTraits& traits,
    SingleThreadTaskRunnerThreadMode thread_mode) {
#if BUILDFLAG(IS_ASMJS)
  return MakeRefCounted<SingleThreadPoolRunner>();
#else
  return GetThreadPoolImpl()->CreateSingleThreadTaskRunner(traits, thread_mode);
#endif
}

#if BUILDFLAG(IS_WIN)
// static
scoped_refptr<SingleThreadTaskRunner> ThreadPool::CreateCOMSTATaskRunner(
    const TaskTraits& traits,
    SingleThreadTaskRunnerThreadMode thread_mode) {
  return GetThreadPoolImpl()->CreateCOMSTATaskRunner(traits, thread_mode);
}
#endif  // BUILDFLAG(IS_WIN)

// static
scoped_refptr<SequencedTaskRunner>
ThreadPool::CreateSequencedTaskRunnerForResource(const TaskTraits& traits,
                                                 const base::FilePath& path) {
#if BUILDFLAG(IS_ASMJS)
  return MakeRefCounted<SingleThreadPoolRunner>();
#else
  return GetThreadPoolImpl()->CreateSequencedTaskRunnerForResource(traits,
                                                                   path);
#endif
}

}  // namespace base
