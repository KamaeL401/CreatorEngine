#include <flowpool/runtime.hpp>

#include <cassert>

namespace flowpool
{
    namespace
    {
        int checked_concurrency(int value)
        {
            if (value < 0)
            {
                throw std::invalid_argument("flowpool: concurrency must be nonnegative");
            }
            return value == 0 ? oneapi::tbb::task_arena::automatic : value;
        }
    } // namespace

    runtime::runtime(runtime_options options) : arena_(checked_concurrency(options.concurrency))
    {
        // Before the arena is initialized, so it is sized against the raised
        // allowance rather than the compute-only one.
        if (options.may_block)
        {
            const std::size_t current = oneapi::tbb::global_control::active_value(
                oneapi::tbb::global_control::max_allowed_parallelism
            );
            const std::size_t wanted = options.concurrency > 0
                ? static_cast<std::size_t>(options.concurrency)
                : current;
            allowance_ = std::make_unique<oneapi::tbb::global_control>(
                oneapi::tbb::global_control::max_allowed_parallelism, current + wanted
            );
        }

        arena_.initialize();
    }

    runtime::~runtime()
    {
        // Contract clause 7. The arena is still standing here -- it is a member, so it
        // outlives this body -- which is what lets a queued request run far enough to
        // settle as cancelled instead of being dropped with a waiter still on it.
        stop_outstanding();

        // A range call cannot be cancelled from outside and has no handle to wait on,
        // so a caller still inside one when the runtime goes is a caller bug, and the
        // best this can do is say where it happened.
        assert(
            calls_.load(std::memory_order_acquire) == 0 &&
            "flowpool: runtime destroyed while a parallel_for call was still running"
        );
    }

    int runtime::concurrency() const
    {
        return arena_.max_concurrency();
    }

    void runtime::drain()
    {
        stop_outstanding();
    }

    void runtime::stop_outstanding()
    {
        // Taken as a copy so a body settling on another thread can deregister itself
        // without waiting on this lock.
        std::vector<std::shared_ptr<detail::request_state>> pending;
        {
            const std::lock_guard<std::mutex> lock(outstanding_mutex_);
            pending = outstanding_;
        }

        for (const auto& state : pending)
        {
            state->cancel();
        }
        for (const auto& state : pending)
        {
            state->wait();
        }
    }

    void runtime::track(std::shared_ptr<detail::request_state> state)
    {
        const std::lock_guard<std::mutex> lock(outstanding_mutex_);
        outstanding_.push_back(std::move(state));
    }

    void runtime::forget(detail::request_state* state) noexcept
    {
        const std::lock_guard<std::mutex> lock(outstanding_mutex_);
        for (auto entry = outstanding_.begin(); entry != outstanding_.end(); ++entry)
        {
            if (entry->get() == state)
            {
                outstanding_.erase(entry);
                return;
            }
        }
    }

    void runtime::require_worker() const
    {
        // A submitted body runs on a worker; a range call can run on the caller, which
        // is why parallel_for has no such requirement. An arena keeps one slot back
        // for a thread that joins it, so a width of one leaves no worker at all and a
        // submitted body would sit in the queue forever. Say so here rather than hang.
        if (arena_.max_concurrency() < 2)
        {
            throw std::invalid_argument(
                "flowpool: submit needs a runtime wider than one; there is no worker to run on"
            );
        }
    }
} // namespace flowpool
