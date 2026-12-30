// SPDX-License-Identifier: AGPL-3.0-or-later
//
// AmigaOS 4 SPE build (gcc 6.4 adtools): that libstdc++ was configured
// without gthreads (_GLIBCXX_HAS_GTHREADS undefined), so <mutex>, <thread> and
// <condition_variable> provide no classes. This header, force-included into
// every C++ unit of the SPE build, supplies std::mutex, std::recursive_mutex,
// std::condition_variable, std::thread and std::this_thread on clib4's
// pthreads. lock_guard/unique_lock come from <mutex> itself (they are
// templates over any lockable type).
#ifndef AMIGAOS_SPE_GTHREADS_H
#define AMIGAOS_SPE_GTHREADS_H

#if defined(__cplusplus) && !defined(_GLIBCXX_HAS_GTHREADS)

#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <errno.h>
#include <chrono>
#include <functional>
#include <iterator> // std::begin/std::end (gcc 6 does not get them transitively)
#include <memory>
#include <mutex>
#include <system_error>
#include <utility>

namespace std
{

class mutex
{
public:
    mutex() { pthread_mutex_init(&m_, nullptr); }
    ~mutex() { pthread_mutex_destroy(&m_); }
    mutex(const mutex &) = delete;
    mutex &operator=(const mutex &) = delete;
    void lock() { pthread_mutex_lock(&m_); }
    bool try_lock() { return pthread_mutex_trylock(&m_) == 0; }
    void unlock() { pthread_mutex_unlock(&m_); }
    typedef pthread_mutex_t *native_handle_type;
    native_handle_type native_handle() { return &m_; }

private:
    pthread_mutex_t m_;
};

class recursive_mutex
{
public:
    recursive_mutex()
    {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&m_, &a);
        pthread_mutexattr_destroy(&a);
    }
    ~recursive_mutex() { pthread_mutex_destroy(&m_); }
    recursive_mutex(const recursive_mutex &) = delete;
    recursive_mutex &operator=(const recursive_mutex &) = delete;
    void lock() { pthread_mutex_lock(&m_); }
    bool try_lock() { return pthread_mutex_trylock(&m_) == 0; }
    void unlock() { pthread_mutex_unlock(&m_); }

private:
    pthread_mutex_t m_;
};

enum class cv_status
{
    no_timeout,
    timeout
};

class condition_variable
{
public:
    condition_variable() { pthread_cond_init(&c_, nullptr); }
    ~condition_variable() { pthread_cond_destroy(&c_); }
    condition_variable(const condition_variable &) = delete;
    condition_variable &operator=(const condition_variable &) = delete;

    void notify_one() { pthread_cond_signal(&c_); }
    void notify_all() { pthread_cond_broadcast(&c_); }

    void wait(unique_lock<mutex> &lock) { pthread_cond_wait(&c_, lock.mutex()->native_handle()); }

    template <typename Predicate>
    void wait(unique_lock<mutex> &lock, Predicate pred)
    {
        while (!pred())
        {
            wait(lock);
        }
    }

    template <typename Rep, typename Period>
    cv_status wait_for(unique_lock<mutex> &lock, const chrono::duration<Rep, Period> &rel)
    {
        // absolute deadline on the realtime clock, as pthread_cond_timedwait wants
        const auto ns = chrono::duration_cast<chrono::nanoseconds>(rel).count();
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        long long total = (long long)ts.tv_nsec + (ns > 0 ? (long long)ns : 0);
        ts.tv_sec += time_t(total / 1000000000LL);
        ts.tv_nsec = long(total % 1000000000LL);
        const int rc = pthread_cond_timedwait(&c_, lock.mutex()->native_handle(), &ts);
        return rc == ETIMEDOUT ? cv_status::timeout : cv_status::no_timeout;
    }

    template <typename Rep, typename Period, typename Predicate>
    bool wait_for(unique_lock<mutex> &lock, const chrono::duration<Rep, Period> &rel, Predicate pred)
    {
        const auto deadline = chrono::steady_clock::now() + rel;
        while (!pred())
        {
            const auto now = chrono::steady_clock::now();
            if (now >= deadline)
            {
                return pred();
            }
            wait_for(lock, deadline - now);
        }
        return true;
    }

    template <typename Clock, typename Duration>
    cv_status wait_until(unique_lock<mutex> &lock, const chrono::time_point<Clock, Duration> &t)
    {
        const auto now = Clock::now();
        if (t <= now)
        {
            return cv_status::timeout;
        }
        return wait_for(lock, t - now);
    }

    template <typename Clock, typename Duration, typename Predicate>
    bool wait_until(unique_lock<mutex> &lock, const chrono::time_point<Clock, Duration> &t, Predicate pred)
    {
        while (!pred())
        {
            if (wait_until(lock, t) == cv_status::timeout)
            {
                return pred();
            }
        }
        return true;
    }

private:
    pthread_cond_t c_;
};

class thread
{
public:
    class id
    {
    public:
        id() noexcept
            : t_(0)
            , valid_(false)
        {
        }
        explicit id(pthread_t t) noexcept
            : t_(t)
            , valid_(true)
        {
        }
        friend bool operator==(id a, id b) noexcept
        {
            return a.valid_ == b.valid_ && (!a.valid_ || pthread_equal(a.t_, b.t_));
        }
        friend bool operator!=(id a, id b) noexcept { return !(a == b); }
        friend bool operator<(id a, id b) noexcept
        {
            return a.valid_ != b.valid_ ? b.valid_ : (uintptr_t)a.t_ < (uintptr_t)b.t_;
        }

    private:
        pthread_t t_;
        bool valid_;
    };

    thread() noexcept
        : t_(0)
        , joinable_(false)
    {
    }

    template <typename F, typename... Args>
    explicit thread(F &&f, Args &&... args)
        : t_(0)
        , joinable_(false)
    {
        auto *fn = new function<void()>(bind(std::forward<F>(f), std::forward<Args>(args)...));
        if (pthread_create(&t_, nullptr, &thread::trampoline, fn) != 0)
        {
            delete fn;
            __throw_system_error(EAGAIN);
        }
        joinable_ = true;
    }

    ~thread()
    {
        if (joinable_)
        {
            terminate();
        }
    }

    thread(const thread &) = delete;
    thread &operator=(const thread &) = delete;
    thread(thread &&o) noexcept
        : t_(o.t_)
        , joinable_(o.joinable_)
    {
        o.joinable_ = false;
    }
    thread &operator=(thread &&o) noexcept
    {
        if (joinable_)
        {
            terminate();
        }
        t_ = o.t_;
        joinable_ = o.joinable_;
        o.joinable_ = false;
        return *this;
    }

    bool joinable() const noexcept { return joinable_; }
    void join()
    {
        if (joinable_)
        {
            pthread_join(t_, nullptr);
            joinable_ = false;
        }
    }
    void detach()
    {
        if (joinable_)
        {
            pthread_detach(t_);
            joinable_ = false;
        }
    }
    id get_id() const noexcept { return joinable_ ? id(t_) : id(); }
    void swap(thread &o) noexcept
    {
        std::swap(t_, o.t_);
        std::swap(joinable_, o.joinable_);
    }
    static unsigned hardware_concurrency() noexcept { return 1; }

private:
    static void *trampoline(void *arg)
    {
        unique_ptr<function<void()>> fn(static_cast<function<void()> *>(arg));
        (*fn)();
        return nullptr;
    }

    pthread_t t_;
    bool joinable_;
};

namespace this_thread
{
inline thread::id get_id() noexcept
{
    return thread::id(pthread_self());
}
inline void yield() noexcept
{
    sched_yield();
}
template <typename Rep, typename Period>
inline void sleep_for(const chrono::duration<Rep, Period> &d)
{
    const auto ns = chrono::duration_cast<chrono::nanoseconds>(d).count();
    if (ns <= 0)
    {
        return;
    }
    struct timespec ts;
    ts.tv_sec = time_t(ns / 1000000000LL);
    ts.tv_nsec = long(ns % 1000000000LL);
    nanosleep(&ts, nullptr);
}
template <typename Clock, typename Duration>
inline void sleep_until(const chrono::time_point<Clock, Duration> &t)
{
    const auto now = Clock::now();
    if (t > now)
    {
        sleep_for(t - now);
    }
}
} // namespace this_thread

} // namespace std

#endif // __cplusplus && !_GLIBCXX_HAS_GTHREADS
#endif // AMIGAOS_SPE_GTHREADS_H
