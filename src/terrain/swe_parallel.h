#pragma once

#include "support/job_pool.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <new>
#include <stdexcept>

namespace swe {

// 只借用已经启动的任务池至本次同步调用结束。调用期间不得重启或销毁池。
// 主调线程负责第 0 条带，另投递至多 N-1 件。run_now 也允许嵌套批次自行取件。
inline uint64_t stripe_keys(int count) {
    static std::atomic<uint64_t> next{0};
    const auto id = next.fetch_add(count,std::memory_order_relaxed);
    if (id > JobPool::ID_MASK - count) throw std::overflow_error("SWE: batch id exhausted");
    return JobPool::key(JobKind::SWE,id);
}

template<class Range>
void parallel_ranges(JobPool *pool, int count, const Range &range) {
    const int n = pool ? std::min(pool->thread_count(),count) : 1;
    if (n < 2) {
        range(0,count);
        return;
    }
    struct Result final : JobResult { std::exception_ptr error; };
    const uint64_t first = stripe_keys(n-1);
    const auto split = [=](int i) { return int(int64_t(i)*count/n); };
    try {
        for (int i = 1; i < n; ++i) {
            const int begin = split(i), end = split(i+1);
            if (!pool->submit(first+i-1, 0.0, [begin,end,&range]() -> std::unique_ptr<JobResult> {
                auto result = std::unique_ptr<Result>(new(std::nothrow) Result);
                if (!result) return {};
                try { range(begin,end); }
                catch (...) { result->error = std::current_exception(); }
                return result;
            })) throw std::runtime_error("SWE: worker submission rejected");
        }
        range(0,split(1));
        for (int i = 1; i < n; ++i) {
            auto r = pool->run_now(first+i-1);
            if (!r) throw std::runtime_error("SWE: interrupted worker batch");
            if (auto error = static_cast<Result &>(*r).error) std::rethrow_exception(error);
        }
    } catch (...) {
        // 取消尚未开始的工作并等待已开始的读取结束，引用的栈对象始终有效。
        pool->drain_range(first,first+n-1);
        throw;
    }
}

} // namespace swe
