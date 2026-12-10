#include "core/application.hpp"
#include <cstdlib>
#include <iostream>

namespace {
    using namespace quaxis::gateway;
    #define CHECK(expr) do { if (!(expr)) { std::cerr << __FILE__ << ':' << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while(false)
    void lifecycle()
    {
        auto app = Application::create(Settings{}); CHECK(app);
        auto first = (*app)->snapshot(); CHECK(first && !first->health.ready);
        CHECK((*app)->start());
        auto running = (*app)->snapshot(); CHECK(running);
        CHECK(running->health.phase == qxs::health::Phase::running);
        CHECK(running->health.live && !running->health.ready);
        CHECK(running->health.dependencies.size() == 2);
        CHECK(!(*app)->start());
        CHECK((*app)->shutdown()); CHECK((*app)->shutdown());
        auto stopped = (*app)->snapshot(); CHECK(stopped);
        CHECK(stopped->health.phase == qxs::health::Phase::stopped);
        CHECK(!stopped->health.live && !stopped->health.ready && !stopped->resources.accepting);
        CHECK(!stopped->workers.accepting && !stopped->scheduler.accepting);
        CHECK(!(*app)->start());
        auto never_started = Application::create(Settings{}); CHECK(never_started);
        CHECK((*never_started)->shutdown());
        auto snap = (*never_started)->snapshot(); CHECK(snap && !snap->resources.accepting);
    }
}
int main() { lifecycle(); std::cout << "Runtime lifecycle checks passed\n"; }
