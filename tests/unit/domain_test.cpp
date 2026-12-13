#include "core/resources.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

namespace {
    using namespace quaxis::gateway;
    using namespace std::chrono_literals;
    // В отличие от assert проверки сохраняются в Release (NDEBUG).
    #define CHECK(expr) do { if (!(expr)) { std::cerr << __FILE__ << ':' << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while(false)
    void contracts()
    {
        const Settings settings;
        CHECK(validate(settings));
        auto bad = settings; bad.limits.buffer_bytes = 1; CHECK(!validate(bad));
        bad = settings; bad.limits.connect_timeout = 20000ms; CHECK(!validate(bad));
        bad = settings; bad.worker_threads = 65; CHECK(!validate(bad));
        bad = settings; bad.log_queue = 16001; CHECK(!validate(bad));
        CHECK(wire_name(Status::schema_mismatch) == "SCHEMA_MISMATCH");
        CHECK(wire_name(CommandState::unknown_outcome) == "UNKNOWN_OUTCOME");
        CHECK(wire_name(DeliveryState::possibly_sent) == "POSSIBLY_SENT");
        CHECK(wire_name(StreamState::reconfiguring) == "RECONFIGURING");
        CHECK(!valid_identifier("http://example.org"));
        CHECK(!valid_identifier(std::string("a\0b",3)));
        // Синтетическая операция существует только в тесте. Это не Bitget API.
        OperationIdentity op{"test.read","test","fixture","r1",Environment::demo,
            OperationKind::rest,Access::public_data,Effect::read,false};
        CallFields call{}; call.request_id = "req-1"; call.operation = op.id;
        const auto received = qxs::ops::Control::Clock::now();
        auto prepared = prepare_context(call,LocalPrincipal{1000},op,settings.limits,received);
        CHECK(prepared); CHECK(prepared->control.deadline == received+15s);
        CHECK(!prepare_context(call,Principal{},op,settings.limits,received));
        const auto parent_deadline = received+10s;
        prepared = prepare_context(call,LocalPrincipal{1000},op,settings.limits,received,{parent_deadline,{}});
        CHECK(prepared); CHECK(prepared->control.deadline == parent_deadline);
        auto late = prepare_context(call,LocalPrincipal{1000},op,settings.limits,received-16s);
        CHECK(!late && late.error().status == Status::timeout);
        std::stop_source stop; (void)stop.request_stop();
        auto canceled = prepare_context(call,LocalPrincipal{1000},op,settings.limits,received,{parent_deadline,stop.get_token()});
        CHECK(!canceled && canceled.error().delivery == DeliveryState::not_sent);
        call.max_age = 0ms;
        CHECK(!prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        op.cacheable = true; CHECK(prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        call.max_age.reset(); op.cacheable = false; op.effect = Effect::write;
        CHECK(!prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        op.access = Access::private_account;
        auto missing = prepare_context(call,LocalPrincipal{1000},op,settings.limits,received);
        CHECK(!missing && missing.error().status == Status::auth_required);
        call.account_ref = "acct"; CHECK(!prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        call.command_id = "cmd"; CHECK(prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        op.kind = OperationKind::websocket_subscription;
        CHECK(!prepare_context(call,LocalPrincipal{1000},op,settings.limits,received));
        RawPayload raw{RawFormat::json_utf8,R"({"n":1844674407370955161600000,"p":0.00000000000000000001})","application/json"};
        CallResult result; result.raw = raw;
        CHECK(result.raw->data == raw.data);
        result.raw = RawPayload{RawFormat::bytes,std::string("\0\xff",2),"application/octet-stream"};
        CHECK(result.raw->data.size() == 2 && result.raw->data[0] == '\0');
    }
    void resources()
    {
        Settings s; s.limits.clients = 4; s.limits.pending_requests = 8;
        auto budget = ResourceBudget::create(s); CHECK(budget);
        auto lease = (*budget)->acquire({4,2,100}); CHECK(lease);
        auto refused = (*budget)->acquire({1,1,1}); CHECK(!refused);
        CHECK((*budget)->snapshot().used.pending == 2);
        CHECK(!(*budget)->acquire({0,0,std::numeric_limits<std::size_t>::max()}));
        auto moved = std::move(*lease); lease->release();
        CHECK((*budget)->snapshot().used.clients == 4);
        moved.release(); moved.release(); CHECK((*budget)->snapshot().used.bytes == 0);
        CHECK(!(*budget)->acquire({}));
        std::atomic<bool> failed{false};
        std::atomic<unsigned> accepted{0};
        std::vector<std::jthread> threads;
        for (int i = 0; i < 12; ++i) threads.emplace_back([&] {
            for (int iteration = 0; iteration < 2000; ++iteration) {
                auto token = (*budget)->acquire({1,1,64});
                if (token) {
                    ++accepted;
                    const auto snapshot = (*budget)->snapshot();
                    if (snapshot.used.clients > 4 || snapshot.used.pending > 8 ||
                        snapshot.used.bytes > snapshot.capacity.bytes) failed = true;
                } else if (token.error() != std::errc::no_buffer_space) failed = true;
            }
        });
        threads.clear();
        CHECK(!failed && accepted > 0);
        CHECK((*budget)->snapshot().used.clients == 0);
        // Normal saturation cannot consume the reserved control budget.
        const auto cap=(*budget)->snapshot();
        const auto reserve=cap.control_reserve;
        CHECK(reserve.pending>0&&reserve.bytes>0);
        auto normal=(*budget)->acquire({0,cap.capacity.pending-reserve.pending,cap.capacity.bytes-reserve.bytes});CHECK(normal);
        CHECK(!(*budget)->acquire({0,1,1}));
        auto control=(*budget)->acquire({0,reserve.pending,reserve.bytes},ResourceClass::control);CHECK(control);
        CHECK(!(*budget)->acquire({0,1,1},ResourceClass::control));
        normal->release();control->release();CHECK((*budget)->snapshot().used.pending==0);
        auto last = (*budget)->acquire({1,1,1}); CHECK(last);
        (*budget)->close(); CHECK(!(*budget)->acquire({1,0,0}));
        CHECK((*budget)->snapshot().used.clients == 1);
        budget->reset(); last->release(); // lease удерживает State, не объект-владелец.
    }
}
int main() { contracts(); resources(); std::cout << "Domain checks passed\n"; }
