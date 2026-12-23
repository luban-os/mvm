// luban.mvm.contexts: a few contexts of the machine's own that do what must not hold its loop back: a
// shared directory's requests are answered on them (openhal 0.6 §9.14), so that a slow one delays neither
// the other devices nor a pause or a stop.
export module luban.mvm.contexts;

import std;

export namespace luban::mvm {

class Contexts {
public:
    // Gives a job to a context that is free, or to the first that becomes so. A copy may outlive the
    // contexts: what is given after they ended is dropped. A job owns what it uses.
    using Runner = std::function<void(std::function<void()>)>;

    // At least one context, or why there is none.
    static std::expected<Contexts, std::string> start(std::uint32_t count = 4);

    Contexts(Contexts&&) noexcept;
    Contexts& operator=(Contexts&&) noexcept;
    ~Contexts();    // ends them: what has not begun is dropped, what runs is waited for

    Runner runner() const;
    // Ends them without waiting: what has not begun is dropped, what runs goes on by itself.
    void leave();

private:
    struct State;
    explicit Contexts(std::shared_ptr<State> state);
    std::shared_ptr<State> state_;
};

}  // namespace luban::mvm

module :private;

namespace luban::mvm {

// The contexts are the C library's threads, which openkal.task carries: in an ok image a context started
// from openkal.task directly has no state of the library's, and what runs on it could not use it.
struct Contexts::State {
    std::mutex                        lock;
    std::condition_variable           given;
    std::deque<std::function<void()>> waiting;
    bool                              ending { false };
    std::vector<std::thread>          threads;

    void run(std::function<void()> job) {
        {
            const std::scoped_lock held{lock};
            if (ending) return;
            waiting.push_back(std::move(job));
        }
        given.notify_one();
    }

    void end() {
        std::deque<std::function<void()>> dropped;
        {
            const std::scoped_lock held{lock};
            ending = true;
            dropped.swap(waiting);    // destroyed outside the lock: a job may own what takes it
        }
        given.notify_all();
    }

    void serve() {
        std::unique_lock held{lock};
        for (;;) {
            given.wait(held, [this] { return ending || !waiting.empty(); });
            if (ending) return;
            auto job = std::move(waiting.front());
            waiting.pop_front();
            held.unlock();
            job();
            job = {};    // with the lock released: what it owns may take it
            held.lock();
        }
    }
};

Contexts::Contexts(std::shared_ptr<State> state) : state_(std::move(state)) {}
Contexts::Contexts(Contexts&&) noexcept = default;

Contexts& Contexts::operator=(Contexts&& other) noexcept {
    std::swap(state_, other.state_);
    return *this;
}

Contexts::~Contexts() {
    if (!state_) return;
    state_->end();
    for (auto& thread : state_->threads)
        if (thread.joinable()) thread.join();
}

std::expected<Contexts, std::string> Contexts::start(std::uint32_t count) {
    Contexts out{std::make_shared<State>()};
    try {
        for (std::uint32_t i = 0; i < std::max(count, 1u); ++i)
            out.state_->threads.emplace_back([state = out.state_] { state->serve(); });    // holds it while it runs
    } catch (const std::system_error& refused) {
        if (out.state_->threads.empty()) return std::unexpected(std::format("no context can be started here: {}", refused.what()));
    }
    return out;
}

Contexts::Runner Contexts::runner() const {
    return [state = state_](std::function<void()> job) { state->run(std::move(job)); };
}

void Contexts::leave() {
    if (!state_) return;
    state_->end();
    for (auto& thread : state_->threads) thread.detach();
    state_.reset();
}

}  // namespace luban::mvm
