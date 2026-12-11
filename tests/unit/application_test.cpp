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
        // Readiness зависит от обоих реально запущенных компонентов.
        CHECK((*app)->report_dependencies(true,false));
        auto incomplete=(*app)->snapshot();CHECK(incomplete&&!incomplete->health.ready);
        CHECK((*app)->report_dependencies(true,true));
        auto ready=(*app)->snapshot();CHECK(ready&&ready->health.ready);
        {
            auto lease=(*app)->resources().acquire({1,1,4096});CHECK(lease);
            auto busy=(*app)->snapshot();CHECK(busy&&busy->resources.used.clients==1&&busy->resources.used.pending==1&&busy->resources.used.bytes==4096);
        }
        auto free=(*app)->snapshot();CHECK(free&&free->resources.used.clients==0&&free->resources.used.pending==0&&free->resources.used.bytes==0);
        CHECK((*app)->report_dependencies(true,false));
        auto not_ready=(*app)->snapshot();CHECK(not_ready&&!not_ready->health.ready);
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
