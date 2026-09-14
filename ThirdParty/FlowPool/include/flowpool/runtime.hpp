#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace flowpool
{
    struct runtime_options
    {
        // Includes participating callers. Zero selects oneTBB's automatic concurrency.
        int concurrency = 0;

        // Whether work sent here may park in the kernel -- a file read, a shader
        // compile, a socket. oneTBB sizes its worker pool for compute, where a
        // thread that stops running is a thread with nothing left to give; a
        // blocked worker instead holds a slot it cannot be stolen from. Saying so
        // here asks the process for room beyond the compute sizing, for as long as
        // this runtime lives.
        //
        // A runtime that serves a frame leaves this false. The flag buys room, not
        // permission: blocking work does not belong on a frame's runtime either way.
        bool may_block = false;
    };

    // How the range is cut, which is a statement about the work rather than about the
    // machine. Splitting an index range at all assumes the elements cost about the
    // same; when they do not, the cut has to be fine enough that a chunk holding the
    // expensive ones can still be taken off a thread that is behind.
    enum class range_split
    {
        // oneTBB's auto_partitioner. Cuts as far as the load asks and no further, so
        // few large chunks when elements are alike. The default, and wrong for work
        // whose per-element cost varies a lot.
        adaptive,
        // oneTBB's simple_partitioner. Cuts all the way down to grain, so an uneven
        // element cannot drag a whole chunk with it. Pays more scheduling for that.
        fixed
    };

    // What an element has to be before a chunk of a range holding it can be handed
    // to another thread: copyable by a byte copy, with no destructor to run and no
    // invariant a byte copy would break. Contiguous storage of such elements is the
    // shape this layer is built to split.
    //
    // This is what the language can check, and it is not the whole contract. A
    // struct holding a raw pointer is trivially copyable and passes; the pointer is
    // then exactly the scattered indirection the constraint exists to keep out. What
    // it does catch is the direct form -- an array of pointers, or of anything with
    // a destructor -- which is the mistake that has actually been made here.
    template <class T>
    concept range_element =
        std::is_trivially_copyable_v<std::remove_const_t<T>> &&
        !std::is_pointer_v<std::remove_const_t<T>>;

    // Where a submitted request ended up. Leaving `running` is final.
    //
    // cancelled and failed stay apart on purpose: one is "I stopped it" and the other
    // is "it died for a reason I do not know", and a caller answers those differently.
    enum class request_status
    {
        running,
        complete,
        cancelled,
        failed
    };

    class runtime;

    namespace detail
    {
        class request_state;

        template <class Input, class Function, class Output>
        class request_body;

        // Counts the calls a runtime is serving so its destructor can report a caller
        // that outlived it. Release keeps the count and drops the check.
        class call_guard
        {
        public:
            explicit call_guard(std::atomic<int>& calls) : calls_(calls)
            {
                calls_.fetch_add(1, std::memory_order_relaxed);
            }
            ~call_guard()
            {
                calls_.fetch_sub(1, std::memory_order_release);
            }

            call_guard(const call_guard&) = delete;
            call_guard& operator=(const call_guard&) = delete;

        private:
            std::atomic<int>& calls_;
        };

        // Stands in for an absent input or an absent result, so one body template
        // covers every combination instead of four near-copies.
        struct nothing
        {
        };

        template <class T>
        using stored = std::conditional_t<std::is_void_v<T>, nothing, T>;

        // What a request handle and its running body share. Whichever outlives the
        // other keeps this alive, so a caller may drop the handle mid-flight and a
        // body may finish after the caller has stopped waiting.
        //
        // The templated part -- input, callable, result -- lives in the derived
        // holder. This base is the type a runtime's outstanding list can name.
        class request_state
        {
        public:
            request_state() = default;
            virtual ~request_state() = default;

            request_state(const request_state&) = delete;
            request_state& operator=(const request_state&) = delete;

            // Asks, and returns. A body already running keeps running until it next
            // looks; ranges it opened with this scope stop taking new chunks.
            void cancel() noexcept
            {
                cancelled_.store(true, std::memory_order_release);
                context_.cancel_group_execution();
            }

            [[nodiscard]] bool cancel_requested() const noexcept
            {
                return cancelled_.load(std::memory_order_acquire);
            }

            [[nodiscard]] request_status status() const noexcept
            {
                return status_.load(std::memory_order_acquire);
            }

            void wait()
            {
                std::unique_lock<std::mutex> lock(mutex_);
                settled_.wait(
                    lock,
                    [this] { return status_.load(std::memory_order_acquire) != request_status::running; }
                );
            }

            [[nodiscard]] std::exception_ptr failure() const noexcept
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                return failure_;
            }

            // This request's cancellation scope. Ranges opened with it inside the
            // body stop when the request is cancelled.
            [[nodiscard]] oneapi::tbb::task_group_context& context() noexcept
            {
                return context_;
            }

            // Runs the body and settles the state. The holder defines it, because
            // only the holder knows what the body is.
            virtual void run() noexcept = 0;

        protected:
            // The last thing that happens, and it has to be. A waiter woken here must
            // not be able to see storage this request was still holding, so the holder
            // releases the callable and the input before calling this.
            void settle(request_status final, std::exception_ptr error) noexcept
            {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    failure_ = std::move(error);
                }
                status_.store(final, std::memory_order_release);
                settled_.notify_all();
            }

        private:
            std::atomic<bool> cancelled_{false};
            std::atomic<request_status> status_{request_status::running};
            mutable std::mutex mutex_;
            std::condition_variable settled_;
            std::exception_ptr failure_;
            oneapi::tbb::task_group_context context_{oneapi::tbb::task_group_context::isolated};
        };
    } // namespace detail

    // Handed to a request's body. Reading it is how a body cooperates with
    // cancellation; passing it to parallel_for is how a range does.
    //
    // Copying is cheap, and a copy is valid for as long as the body runs. It must not
    // outlive the body: it points at state the request owns.
    class cancellation
    {
    public:
        [[nodiscard]] bool requested() const noexcept
        {
            return state_->cancel_requested();
        }

    private:
        friend class runtime;

        // The holder builds one of these for the body it is about to call. Nothing
        // else can: a cancellation with no request behind it means nothing.
        template <class, class, class>
        friend class detail::request_body;

        explicit cancellation(detail::request_state& state) noexcept : state_(&state)
        {
        }

        [[nodiscard]] oneapi::tbb::task_group_context& context() const noexcept
        {
            return state_->context();
        }

        detail::request_state* state_;
    };

    namespace detail
    {
        template <class Input, class Function, class Output>
        class request_body final : public request_state
        {
        public:
            template <class I, class F>
            request_body(I&& input, F&& function)
                : input_(std::forward<I>(input)), function_(std::forward<F>(function))
            {
            }

            void run() noexcept override
            {
                request_status final = request_status::complete;
                std::exception_ptr error;
                try
                {
                    if (!cancel_requested())
                    {
                        invoke();
                    }
                }
                catch (...)
                {
                    error = std::current_exception();
                }

                if (error)
                {
                    final = request_status::failed;
                }
                else if (cancel_requested())
                {
                    // A body that was asked to stop reports cancelled whether or not
                    // it noticed in time. Its output may be half written, and a half
                    // written output is not a result -- contract clause 6.
                    final = request_status::cancelled;
                }

                // Clause 4: the callable and the input go before completion is
                // published, never after.
                function_.reset();
                input_.reset();
                settle(final, std::move(error));
            }

            // Reachable only once status() is complete, which is the only state that
            // lets a caller ask.
            [[nodiscard]] stored<Output>& result() noexcept
            {
                return *output_;
            }

        private:
            void invoke()
            {
                const cancellation scope(*this);
                if constexpr (std::is_void_v<Output>)
                {
                    std::invoke(*function_, *input_, scope);
                    output_.emplace();
                }
                else
                {
                    output_.emplace(std::invoke(*function_, *input_, scope));
                }
            }

            std::optional<Input> input_;
            std::optional<Function> function_;
            std::optional<stored<Output>> output_;
        };
    } // namespace detail

    // A submitted piece of work, and the only handle to it.
    //
    // Move-only, and there is no way to copy the work or detach from it: the request
    // owns the input and the result, so a body left running with no handle would be
    // writing into storage nobody can account for.
    template <class Output>
    class request
    {
    public:
        request() noexcept = default;

        // Cancels and waits when the work is still running. That is the only policy
        // that is both safe and bounded: detaching leaves a body writing into storage
        // that is going away, and waiting without cancelling blocks for however long
        // the body decides to take.
        //
        // It is a safety net, not the normal path. Call wait() where you mean to.
        ~request()
        {
            if (state_)
            {
                state_->cancel();
                state_->wait();
            }
        }

        request(request&& other) noexcept
            : state_(std::move(other.state_)), reach_(other.reach_)
        {
            other.reach_ = nullptr;
        }

        request& operator=(request&& other) noexcept
        {
            if (this != &other)
            {
                if (state_)
                {
                    state_->cancel();
                    state_->wait();
                }
                state_ = std::move(other.state_);
                reach_ = other.reach_;
                other.reach_ = nullptr;
            }
            return *this;
        }

        request(const request&) = delete;
        request& operator=(const request&) = delete;

        [[nodiscard]] bool valid() const noexcept
        {
            return state_ != nullptr;
        }

        // Asks the body to stop and returns. Safe to call more than once, and safe on
        // work that has already settled.
        void cancel() noexcept
        {
            if (state_)
            {
                state_->cancel();
            }
        }

        // Blocks until the work leaves `running`. After this returns, status() is
        // final and the result, if there is one, can be taken.
        void wait()
        {
            if (state_)
            {
                state_->wait();
            }
        }

        [[nodiscard]] request_status status() const noexcept
        {
            // An empty handle never had work; valid() is the question to ask first.
            return state_ ? state_->status() : request_status::running;
        }

        // Why it failed. Null unless status() is failed.
        [[nodiscard]] std::exception_ptr failure() const noexcept
        {
            return state_ ? state_->failure() : std::exception_ptr{};
        }

        // Moves the result out and releases the request. Throws unless status() is
        // complete: there is deliberately no route to the output of work that was
        // cancelled or that threw, because a partial write is not a result.
        Output take()
        {
            if (!state_ || state_->status() != request_status::complete)
            {
                throw std::logic_error("flowpool: take() on a request that did not complete");
            }
            // The state stays: it has already settled, so holding it costs a
            // settled object and keeps status() answering truthfully afterwards.
            if constexpr (!std::is_void_v<Output>)
            {
                return std::move(*reach_(*state_));
            }
        }

    private:
        friend class runtime;

        using reacher = detail::stored<Output>* (*)(detail::request_state&);

        request(std::shared_ptr<detail::request_state> state, reacher reach) noexcept
            : state_(std::move(state)), reach_(reach)
        {
        }

        std::shared_ptr<detail::request_state> state_;
        reacher reach_ = nullptr;
    };

    class runtime
    {
    public:
        explicit runtime(runtime_options options = {});

        // Cancels every outstanding request, waits for them, then tears the arena
        // down. A runtime that has been through this is gone; there is no re-entry.
        ~runtime();

        runtime(const runtime&) = delete;
        runtime& operator=(const runtime&) = delete;
        runtime(runtime&&) = delete;
        runtime& operator=(runtime&&) = delete;

        [[nodiscard]] int concurrency() const;

        // Cancels every outstanding request and waits for them, leaving the runtime
        // usable. This is what a host calls when the subject of the work is going
        // away -- a scene unload -- and it means to keep running afterwards.
        void drain();

        // Each call joins its range work, also before propagating an exception.
        // The shared callable and its referenced storage must support concurrent invocation.
        template <class Function>
            requires std::invocable<const std::remove_reference_t<Function>&, std::size_t, std::size_t>
        void parallel_for(std::size_t count, std::size_t grain, Function&& function)
        {
            parallel_for(count, grain, range_split::adaptive, std::forward<Function>(function));
        }

        template <class Function>
            requires std::invocable<const std::remove_reference_t<Function>&, std::size_t, std::size_t>
        void parallel_for(std::size_t count, std::size_t grain, range_split split, Function&& function)
        {
            // Cancellation isolation: an enclosing cancellation must not turn a partial
            // result into a successful return. A call with no scope of its own makes
            // one, which is exactly why request-level cancellation needs the overload
            // below instead of this one.
            oneapi::tbb::task_group_context context(oneapi::tbb::task_group_context::isolated);
            run_range(count, grain, split, context, std::forward<Function>(function));
        }

        // The range this layer is built for: contiguous storage, named rather than
        // counted, holding elements a chunk of which can be moved between threads.
        //
        // The body is handed its own chunk as a span and nothing else. It has no base
        // pointer and no total count, so it cannot read or write another chunk's
        // elements -- the property a runtime safety system would otherwise have to
        // watch for. Whatever the body needs beyond its elements it still captures,
        // and this says nothing about that.
        //
        // std::span means any contiguous standard container works and nothing else
        // does: vector, array, a C array, a subspan of one.
        //
        //   cpu.parallel_for(std::span{instances}, 256,
        //       [](std::span<FoliageInstance> chunk) { for (auto& one : chunk) ... });
        //
        // grain is a floor on how small a chunk may get, not the chunk size.
        template <class T, class Function>
            requires range_element<T> &&
                     std::invocable<const std::remove_reference_t<Function>&, std::span<T>>
        void parallel_for(std::span<T> elements, std::size_t grain, Function&& function)
        {
            parallel_for(elements, grain, range_split::adaptive, std::forward<Function>(function));
        }

        template <class T, class Function>
            requires range_element<T> &&
                     std::invocable<const std::remove_reference_t<Function>&, std::span<T>>
        void parallel_for(
            std::span<T> elements, std::size_t grain, range_split split, Function&& function
        )
        {
            parallel_for(
                elements.size(),
                grain,
                split,
                [elements, &function](std::size_t first, std::size_t last)
                { std::invoke(std::as_const(function), elements.subspan(first, last - first)); }
            );
        }

        // The same range, cut the same way, but stopping when the request that owns
        // this scope is cancelled. Meant for ranges opened inside a request body,
        // which is where the scope comes from.
        //
        // The call still joins before it returns. Cancelling means chunks not yet
        // started are skipped, not that the caller walks away from running ones.
        template <class Function>
            requires std::invocable<const std::remove_reference_t<Function>&, std::size_t, std::size_t>
        void parallel_for(cancellation scope, std::size_t count, std::size_t grain, Function&& function)
        {
            parallel_for(scope, count, grain, range_split::adaptive, std::forward<Function>(function));
        }

        template <class Function>
            requires std::invocable<const std::remove_reference_t<Function>&, std::size_t, std::size_t>
        void parallel_for(
            cancellation scope,
            std::size_t count,
            std::size_t grain,
            range_split split,
            Function&& function
        )
        {
            run_range(count, grain, split, scope.context(), std::forward<Function>(function));
        }

        // Runs the body on this runtime's workers and hands back the only handle to
        // it. The request owns `input` from here on, so the caller's copy is gone and
        // its lifetime question with it -- which is the whole difference between this
        // and handing a lambda some captures and hoping.
        //
        // Everything the request needs exists before the work is published, so a throw
        // from this call means nothing was submitted.
        //
        // The body is called as body(input, cancellation).
        template <class Input, class Function>
            requires std::invocable<std::decay_t<Function>&, std::decay_t<Input>&, cancellation>
        [[nodiscard]] auto submit(Input&& input, Function&& function)
            -> request<std::invoke_result_t<std::decay_t<Function>&, std::decay_t<Input>&, cancellation>>
        {
            using input_type = std::decay_t<Input>;
            using function_type = std::decay_t<Function>;
            using output_type = std::invoke_result_t<function_type&, input_type&, cancellation>;
            return publish<input_type, function_type, output_type>(
                std::forward<Input>(input), std::forward<Function>(function)
            );
        }

        // No owned input. Whatever the body captured is the caller's problem -- nothing
        // here can check that it outlives the work. Prefer the overload above, which
        // can.
        //
        // The body is called as body(cancellation).
        template <class Function>
            requires std::invocable<std::decay_t<Function>&, cancellation>
        [[nodiscard]] auto submit(Function&& function)
            -> request<std::invoke_result_t<std::decay_t<Function>&, cancellation>>
        {
            using function_type = std::decay_t<Function>;
            using output_type = std::invoke_result_t<function_type&, cancellation>;

            // Adapts body(cancellation) to the body(input, cancellation) the holder
            // calls, with the placeholder standing in for the input.
            auto adapted =
                [body = std::forward<Function>(function)](detail::nothing&, cancellation scope) mutable
                -> output_type { return std::invoke(body, scope); };

            return publish<detail::nothing, decltype(adapted), output_type>(
                detail::nothing{}, std::move(adapted)
            );
        }

    private:
        template <class Function>
        void run_range(
            std::size_t count,
            std::size_t grain,
            range_split split,
            oneapi::tbb::task_group_context& context,
            Function&& function
        )
        {
            if (grain == 0)
            {
                throw std::invalid_argument("flowpool: grain must be positive");
            }
            if (count == 0)
            {
                return;
            }

            const detail::call_guard serving(calls_);
            arena_.execute(
                [&]
                {
                    // Work isolation. A thread waiting here runs this call's ranges and
                    // nothing else, so a body is never resumed inside a nested call and
                    // per-thread state stays sequenced within the thread.
                    oneapi::tbb::this_task_arena::isolate(
                        [&]
                        {
                            const oneapi::tbb::blocked_range<std::size_t> whole(0, count, grain);
                            const auto body = [&](const oneapi::tbb::blocked_range<std::size_t>& range)
                            {
                                std::invoke(std::as_const(function), range.begin(), range.end());
                            };
                            if (split == range_split::fixed)
                            {
                                oneapi::tbb::simple_partitioner partitioner;
                                oneapi::tbb::parallel_for(whole, body, partitioner, context);
                            }
                            else
                            {
                                oneapi::tbb::auto_partitioner partitioner;
                                oneapi::tbb::parallel_for(whole, body, partitioner, context);
                            }
                        }
                    );
                }
            );
        }

        template <class Input, class Function, class Output, class I, class F>
        request<Output> publish(I&& input, F&& function)
        {
            using holder_type = detail::request_body<Input, Function, Output>;

            require_worker();

            // Clause 1: built and registered, and only then handed to the arena. A
            // throw anywhere above the enqueue leaves nothing published.
            auto holder = std::make_shared<holder_type>(std::forward<I>(input), std::forward<F>(function));
            track(holder);

            try
            {
                arena_.enqueue(
                    [owner = this, holder]
                    {
                        holder->run();
                        owner->forget(holder.get());
                    }
                );
            }
            catch (...)
            {
                forget(holder.get());
                throw;
            }

            return request<Output>(
                std::move(holder),
                [](detail::request_state& state) -> detail::stored<Output>*
                { return &static_cast<holder_type&>(state).result(); }
            );
        }

        void require_worker() const;
        void track(std::shared_ptr<detail::request_state> state);
        void forget(detail::request_state* state) noexcept;
        void stop_outstanding();

        std::atomic<int> calls_{0};
        // Held before the arena so the process still has the room while the arena
        // comes apart. Null unless the options asked to block.
        std::unique_ptr<oneapi::tbb::global_control> allowance_;
        oneapi::tbb::task_arena arena_;

        // Everything submitted and not yet settled, so shutdown and drain can find it.
        // Entries leave as their bodies finish.
        std::mutex outstanding_mutex_;
        std::vector<std::shared_ptr<detail::request_state>> outstanding_;
    };
} // namespace flowpool
