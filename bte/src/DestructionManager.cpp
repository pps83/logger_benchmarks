#include "DestructionManager.h"
#include "sysutil.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <vector>
#include <assert.h>
#include <stdlib.h>
#if defined(__MINGW32__) && !defined(__MINGW64__)
#include <stdio.h>
#include <thread>
#endif

struct DestructionManagerImpl
{
    struct Entry
    {
        int index;
        std::shared_ptr<void> ptr;
        void (*callback)() = nullptr;

        void destroy()
        {
            if (callback)
                callback();
            else
                ptr.reset();
        }
    };
    // A spin lock: std::mutex links the C++ library's error tables into every program that logs
    struct Lock
    {
        std::atomic_flag& busy;

        explicit Lock(std::atomic_flag& flag) : busy(flag)
        {
            while (busy.test_and_set(std::memory_order_acquire))
                yieldThread();
        }
        ~Lock()
        {
            busy.clear(std::memory_order_release);
        }
    };
    std::atomic_flag busy;
    std::vector<Entry> entries; // ascending by index, each index in the order of registration
    bool destroying = false;

    void add(Entry entry)
    {
        assert(entry.ptr || entry.callback);
        Lock lock(busy);
        // A singleton that first appears in the teardown can be given no place in its order: a bug in the caller
        if (destroying)
            abort();
        if (entries.empty())
            entries.reserve(32);
        auto at = entries.end();
        while (at != entries.begin() && (at - 1)->index > entry.index)
            --at;
        entries.insert(at, std::move(entry));
    }

    void destroyAll()
    {
        {
            Lock lock(busy);
            destroying = true;
        }
        // Free the vector before the last callbacks run so the leak report does not count it.
        std::array<Entry, 8> stack_entries;
        size_t stack_count = std::min(entries.size(), stack_entries.size());
        for (size_t i = 0; i < stack_count; ++i)
            stack_entries[i] = std::move(entries[i]);
        // Destroy remaining higher-index entries first, in descending order.
        for (size_t i = entries.size(); i > stack_count; --i)
            entries[i-1].destroy();
        entries.clear();
        entries.shrink_to_fit(); // release dynamic entries
        // Destroy stack entries last, descending (reverse of ascending storage = LIFO for equal index).
        for (size_t i = stack_count; i > 0; --i)
            stack_entries[i-1].destroy();
    }

    ~DestructionManagerImpl()
    {
        destroyAll();
    }
};

#if defined(__MINGW32__) && !defined(__MINGW64__)
struct EndsWithItsThread
{
    ~EndsWithItsThread()
    {
    }
};

// 32-bit MinGW calls atexit at a process's first float format and first thread_local destructor, and atexit waits
// while exit() runs, so a thread that the exit joins must not make either. The thread id makes libgcc's thread key
// before libstdc++'s: made during the exit, it would get the slot that libstdc++ frees there
static bool makeRuntimesFirstCalls()
{
    char number[32];
    snprintf(number, sizeof(number), "%f", 0.0);
    static_cast<void>(std::this_thread::get_id());
    thread_local EndsWithItsThread first;
    static_cast<void>(first);
    return true;
}
#endif

// Created on first use, so registrations from earlier initializers are not lost
static DestructionManagerImpl& destructionManager()
{
    static DestructionManagerImpl instance;
#if defined(__MINGW32__) && !defined(__MINGW64__)
    // After the instance: what the calls register, the end of the main thread's thread_locals too, ends before it
    [[maybe_unused]] static const bool firstCallsMade = makeRuntimesFirstCalls();
#endif
    return instance;
}

// Created before user-level statics, so it is destroyed after them
struct DestructionManagerEarlyInit
{
    DestructionManagerEarlyInit()
    {
        destructionManager();
    }
};

#ifdef __GNUC__
static DestructionManagerEarlyInit gDestructionManagerEarlyInit __attribute__((init_priority(101)));
#else
#ifdef _MSC_VER
#pragma warning(disable : 4073) // initializers put in lib initialization area
#pragma init_seg(lib)
#endif
static DestructionManagerEarlyInit gDestructionManagerEarlyInit;
#endif

void DestructionManager::registerShared(int index, std::shared_ptr<void> ptr)
{
    destructionManager().add({index, std::move(ptr)});
}

void DestructionManager::onDestroy(int index, void (*callback)())
{
    destructionManager().add({index, {}, callback});
}

void DestructionManager::destroyNow()
{
    destructionManager().destroyAll();
}
