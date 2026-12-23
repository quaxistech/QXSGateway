#include <quaxis/gateway/client.hpp>
#include "core/stream_wire.hpp"
#include "core/config.hpp"
#include "access/policy.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>

namespace c = quaxis::gateway::client;
using namespace std::chrono_literals;
namespace {
    bool identity(std::string_view text, std::optional<std::uint32_t>& result) {
        std::uint32_t value{};
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
            value == std::numeric_limits<std::uint32_t>::max() || result) return false;
        result = value;
        return true;
    }
    // Offline validation. Reuses the same parsers as gatewayd, with no
    // listener, upstream request, database creation or credential disclosure.
    int validate_config(int argc,char** argv){
        namespace g=quaxis::gateway;
        if(argc<5||std::string_view(argv[2])!="validate"||(argc-3)%2!=0)return 2;
        std::filesystem::path settings,access,catalog;
        for(int i=3;i<argc;i+=2){
            const std::string_view option=argv[i];const std::filesystem::path value=argv[i+1];
            if(value.empty())return 2;
            if(option=="--settings"&&settings.empty())settings=value;
            else if(option=="--access"&&access.empty())access=value;
            else if(option=="--catalog"&&catalog.empty())catalog=value;
            else return 2;
        }
        if(!settings.empty()&&!g::load_settings(settings)){std::cerr<<"Settings rejected\n";return 1;}
        if(!access.empty()&&!g::access::Policy::load(access)){std::cerr<<"Access policy rejected\n";return 1;}
        if(!catalog.empty()){
            auto registry=g::exchanges::builtin_registry();
            if(!registry){std::cerr<<"Registry rejected\n";return 1;}
            g::catalog::MultiStore store(std::move(*registry));
            if(!store.initialize(catalog)){std::cerr<<"Catalog rejected\n";return 1;}
        }
        std::cout<<"Configuration OK\n";return 0;
    }
    void usage() {
        std::cerr << "Usage: gatewayctl [--socket PATH | --remote HTTPS_ORIGIN CA CERT KEY]\n"
            " [--token-file PATH] [--server-uid UID] [--server-gid GID] [--allow-ip IP]...\n"
            " health|status|diagnostics|capabilities|call|reload|subscribe|subscribe-frames|recovery|reconcile\n"
            " gatewayctl config validate [--settings PATH] [--access PATH] [--catalog PATH]\n"
            " snapshot|reload-checked|reconcile-checked\n"
            "Call/subscribe/recovery/reconcile and checked commands read JSON from stdin.\n";
    }
}
int main(int argc, char** argv) {
    try {
        if(argc>1&&std::string_view(argv[1])=="config")return validate_config(argc,argv);
        c::Options options;
        int i = 1;
        if (i < argc && std::string_view(argv[i]) == "--socket" && i + 1 < argc) {
            options.unix_socket = argv[i+1]; i += 2;
        } else if (i < argc && std::string_view(argv[i]) == "--remote" && i + 4 < argc) {
            options.https_origin = argv[i+1]; options.ca_file = argv[i+2];
            options.certificate_file = argv[i+3]; options.key_file = argv[i+4]; i += 5;
        } else {
            const auto* x = std::getenv("XDG_RUNTIME_DIR");
            if (!x || !*x) { usage(); return 2; }
            options.unix_socket = (std::filesystem::path(x)/"quaxis-gateway/gateway.sock").string();
        }
        // Эти параметры задаёт оператор клиента, не ответ удалённого сервера.
        // UID/GID нельзя определять по владельцу pathname сокета.
        while (i < argc && std::string_view(argv[i]).starts_with("--")) {
            if (i + 1 >= argc) { usage(); return 2; }
            const std::string_view option = argv[i++], value = argv[i++];
            if (option == "--token-file" && options.token_file.empty()) options.token_file = value;
            else if (option == "--server-uid") { if (!identity(value, options.unix_server_uid)) return 2; }
            else if (option == "--server-gid") { if (!identity(value, options.unix_server_gid)) return 2; }
            else if (option == "--allow-ip" && options.allowed_nonpublic_ips.size() < 64)
                options.allowed_nonpublic_ips.emplace_back(value);
            else { usage(); return 2; }
        }
        if (i >= argc) { usage(); return 2; }
        const std::string_view cmd = argv[i++];
        if (i != argc) return 2;
        std::string input;
        if (cmd == "call" || cmd == "subscribe" || cmd == "subscribe-frames" || cmd == "recovery" ||
            cmd == "reconcile" || cmd == "reload-checked" || cmd == "reconcile-checked") {
            char ch;
            while (std::cin.get(ch)) {
                if (input.size() >= 2U*1024U*1024U) return 2;
                input.push_back(ch);
            }
            if (input.empty()) return 2;
        }
        if (cmd == "subscribe" || cmd == "subscribe-frames") {
            auto s = c::Stream::open(options);
            if (!s) { std::cerr << "Stream open failed\n"; return 1; }
            if (!(*s)->send(input, 10s)) { std::cerr << "Stream send failed\n"; return 1; }
            while (true) {
                auto message = (*s)->next_frame(60s);
                if (!message) {
                    if (message.error().kind == c::FailureKind::timeout) continue;
                    std::cerr << "Stream closed\n"; return 1;
                }
                bool terminal=false;
                if(!message->binary&&message->json.size()<=4096){
                    auto frame=qxs::parse_json(message->json);
                    terminal=frame&&frame->is_object()&&frame->as_object().contains("type")&&
                        frame->as_object().at("type")=="error";
                }
                if(cmd=="subscribe"){
                    if(message->binary){std::cerr<<"Binary stream requires subscribe-frames\n";return 1;}
                    std::cout<<message->json<<std::endl;
                }else{
                    // CLI record: type byte (0 JSON,1 binary), BE u32 length,
                    // then unchanged IPC text or binary frame. Never base64.
                    std::string bytes;
                    if(message->binary){auto encoded=quaxis::gateway::stream_wire::encode(message->json,message->payload,options.response_limit);
                        if(!encoded)return 1;
                        bytes=std::move(*encoded);}
                    else bytes=std::move(message->json);
                    if(bytes.size()>std::numeric_limits<std::uint32_t>::max())return 1;
                    const auto n=static_cast<std::uint32_t>(bytes.size());
                    std::cout.put(message->binary?'\1':'\0');
                    for(const unsigned shift:{24U,16U,8U,0U})std::cout.put(static_cast<char>(static_cast<unsigned char>((n>>shift)&0xffU)));
                    std::cout.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));std::cout.flush();
                }
                if (!std::cout||terminal) return 1;
            }
        }
        c::Route route;
        if (cmd == "health") route = c::Route::health;
        else if (cmd == "status" || cmd == "diagnostics") route = c::Route::status;
        else if (cmd == "capabilities") route = c::Route::capabilities;
        else if (cmd == "snapshot") route = c::Route::snapshot;
        else if (cmd == "reload-checked") route = c::Route::reload_checked;
        else if (cmd == "reconcile-checked") route = c::Route::reconcile_checked;
        else if (cmd == "call") route = c::Route::call;
        else if (cmd == "reload") { route = c::Route::reload; input = "{}"; }
        else if (cmd == "recovery") route = c::Route::recovery;
        else if (cmd == "reconcile") route = c::Route::reconcile;
        else { usage(); return 2; }
        auto client = c::Client::create(std::move(options));
        if (!client) { std::cerr << "Client configuration rejected\n"; return 1; }
        auto submitted = (*client)->request(route, std::move(input), 70s);
        if (!submitted) { std::cerr << "Request admission failed\n"; return 1; }
        auto outcome = submitted->get();
        if (!outcome) {
            std::cerr << (outcome.error().possibly_sent?"IPC_POSSIBLY_SENT\n":"IPC_NOT_SENT\n");
            return 1;
        }
        std::cout << outcome->json << '\n';
        return outcome->http_status >= 200 && outcome->http_status < 300 ? 0 : 1;
    } catch (...) { std::cerr << "Gateway client failed\n"; return 1; }
}
