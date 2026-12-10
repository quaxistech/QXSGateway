#include "core/config.hpp"
#include "core/request.hpp"
#include <cstdlib>
#include <iostream>

namespace {
    using namespace quaxis::gateway;
    #define CHECK(expr) do { if (!(expr)) { std::cerr << __FILE__ << ':' << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while(false)
}
int main()
{
    using namespace std::chrono_literals;
    auto defaults = parse_settings(R"({"schema_version":1})");
    CHECK(defaults && defaults->limits.total_timeout == 15s && defaults->limits.clients == 64);
    auto custom = parse_settings(R"({"schema_version":1,"limits":{"clients":2,"safe_read_retries":0},"runtime":{"worker_threads":1},"debug_logging":true})");
    CHECK(custom && custom->limits.clients == 2 && custom->limits.safe_read_retries == 0 && custom->worker_threads == 1 && custom->debug_logging);
    for (const auto* invalid : {"{}", "[]", R"({"schema_version":2})",R"({"schema_version":1,"schema_version":1})",
        R"({"schema_version":1,"remote":true})",R"({"schema_version":1,"limits":{"unknown":1}})",
        R"({"schema_version":1,"limits":{"clients":0}})",R"({"schema_version":1,"limits":{"clients":1.0}})",
        R"({"schema_version":1,"runtime":{"worker_threads":-1}})",R"({"schema_version":1,"limits":{"buffer_bytes":1}})",
        R"({"schema_version":1,"debug_logging":"true"})"}) CHECK(!parse_settings(invalid));
    CHECK(!parse_settings(std::string(65537,' ')));
    const std::string body = R"( {"request_id":"r1","operation":"test.read","params":{"n":1844674407370955161600000,"precise":"0.00000000000000000001"},"timeout_ms":1000} )";
    auto request = parse_call(body,defaults->limits);
    CHECK(request && request->original_json == body && request->fields.timeout == 1s);
    CHECK(request->params_preview.at("precise").as_string() == "0.00000000000000000001");
    for (const auto* invalid : {"{}",R"({"request_id":"r","operation":"test","params":[]})",
        R"({"request_id":"r","operation":"test","params":{},"url":"https://example.org"})",
        R"({"request_id":"r","operation":"test","params":{},"timeout_ms":0})",
        R"({"request_id":"r","operation":"test","params":{},"timeout_ms":60001})",
        R"({"request_id":"r","operation":"test","params":{"x":1,"x":2}})",
        R"({"request_id":"r","operation":"test","params":{},"account_ref":null})",
        R"({"request_id":"r\u0000","operation":"test","params":{}})"}) CHECK(!parse_call(invalid,defaults->limits));
    auto tiny = defaults->limits; tiny.request_bytes = 4; CHECK(!parse_call(body,tiny));
    std::cout << "Configuration and request checks passed\n";
}
