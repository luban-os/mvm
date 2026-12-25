// The machine's own contexts: a job that waits holds no other back, and ending them drops what has not
// begun.
import std;
import luban.mvm;
import mcpplibs.mtest;

using namespace mcpplibs::mtest;
using namespace luban::mvm;

UTest Contexts__AJobThatWaitsHoldsNoOtherBack{"Contexts.AJobThatWaitsHoldsNoOtherBack", tag{"contexts"}, clause{"MVM-SLOW-WORK"}, [] {
    auto contexts = Contexts::start(2);
    expect(fatal(contexts.has_value()));
    const auto run = contexts->runner();
    std::latch begun{1}, release{1}, other{1};
    std::atomic<int> ended{0};
    run([&] {
        begun.count_down();
        release.wait();
        ++ended;
    });
    begun.wait();
    run([&] { other.count_down(); });
    other.wait();    // while the first is still waiting
    expect(eq(ended.load(), 0));
    release.count_down();
    contexts = std::unexpected("ended");    // which waits for what runs
    expect(eq(ended.load(), 1));
}};

UTest Contexts__WhatIsGivenAfterTheyEndIsDropped{"Contexts.WhatIsGivenAfterTheyEndIsDropped", tag{"contexts"}, clause{"MVM-SLOW-WORK"}, [] {
    auto contexts = Contexts::start(1);
    expect(fatal(contexts.has_value()));
    const auto run = contexts->runner();
    auto begun = std::make_shared<std::latch>(1), release = std::make_shared<std::latch>(1), done = std::make_shared<std::latch>(1);
    auto dropped = std::make_shared<std::atomic<bool>>(false);
    run([=] {
        begun->count_down();
        release->wait();
        done->count_down();
    });
    begun->wait();
    run([dropped] { *dropped = true; });    // not begun: the one context is busy
    contexts->leave();                      // which does not wait
    run([dropped] { *dropped = true; });
    release->count_down();
    done->wait();                           // what ran goes on by itself
    expect(!dropped->load());
}};
