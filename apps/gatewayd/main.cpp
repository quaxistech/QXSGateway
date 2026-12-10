#include "core/application.hpp"
#include "core/config.hpp"
#include "exchanges/bitget/catalog_policy.hpp"
#include <qxs/cli.hpp>
#include <qxs/log.hpp>
#include <qxs/process.hpp>
#include <qxs/version.hpp>
#include <CLI/CLI.hpp>
#include <boost/json.hpp>
#include <array>
#include <iostream>

namespace
{
    using namespace quaxis::gateway;
    // Только контролируемые поля, без пути config, request body, argv,
    // секретов или содержимого исключений. stdout — локальная диагностика,
    // не входящий /v1/status. Логи идут через QXSLib на stderr.
    std::string phase(qxs::health::Phase p)
    {
        switch (p) {
        case qxs::health::Phase::starting: return "STARTING";
        case qxs::health::Phase::running: return "RUNNING";
        case qxs::health::Phase::stopping: return "STOPPING";
        case qxs::health::Phase::stopped: return "STOPPED";
        case qxs::health::Phase::failed: return "FAILED";
        }
        return "FAILED";
    }
    void print_diagnostics(const Diagnostics& d)
    {
        boost::json::object out;
        out["version"] = QXS_GATEWAY_VERSION;
        out["qxslib_version"] = std::string(qxs::version());
        out["phase"] = phase(d.health.phase);
        out["live"] = d.health.live;
        out["ready"] = d.health.ready;
        out["catalog_revision"] = nullptr;
        out["listener_active"] = false;
        out["uptime_ms"] = d.uptime.count();
        out["worker_queued"] = d.workers.queued;
        out["worker_running"] = d.workers.running;
        out["worker_accepted"] = d.workers.accepted;
        out["worker_rejected"] = d.workers.rejected;
        out["schedules"] = d.scheduler.registered;
        out["budget_open"] = d.resources.accepting;
        out["clients"] = d.resources.used.clients;
        out["pending_requests"] = d.resources.used.pending;
        out["buffer_bytes"] = d.resources.used.bytes;
        out["max_clients"] = d.resources.capacity.clients;
        out["max_pending_requests"] = d.resources.capacity.pending;
        out["max_buffer_bytes"] = d.resources.capacity.bytes;
        boost::json::array blocked;
        for (const auto& dep : d.health.dependencies) {
            if (dep.status != qxs::health::Status::healthy || dep.stale)
                blocked.emplace_back(dep.dependency.name);
        }
        out["unready_dependencies"] = std::move(blocked);
        std::cout << boost::json::serialize(out) << std::endl;
    }
    int fail(const char* message)
    {
        std::cerr << message << '\n'; return 1;
    }
}

int main(int argc, char** argv)
{
    try {
        CLI::App cli{"QXSGateway foundation (no network listeners)"};
        qxs::cli::ServiceOptions options;
        auto configured = qxs::cli::configure_service(cli,options,"gatewayd",QXS_GATEWAY_VERSION);
        if (!configured) return fail("CLI configuration failed");
        bool diagnostics = false;
        std::string catalog_dir;
        cli.add_option("--check-catalog",catalog_dir,"Validate Bitget catalog offline; no network or activation");
        cli.add_flag("--diagnostics",diagnostics,"Start core, print diagnostics, then shut down");
        const auto parsed = qxs::cli::parse(cli,argc,argv,std::cout,std::cerr);
        if (!parsed.run) return parsed.exit_code;
        if (!catalog_dir.empty()) {
            if (!options.config.empty() || options.check_config || diagnostics)
                return fail("Choose catalog inspection alone");
            auto revision=catalog::Revision::load(catalog_dir,bitget::catalog_trust());
            if (!revision) {
                // Не печатаем путь, содержимое документа и произвольный what().
                std::cerr << "Catalog rejected: " << catalog::issue_name(revision.error().issue) << '\n';
                return 1;
            }
            boost::json::object result;
            result["catalog_revision"]=(*revision)->id();
            result["documented_operations"]=(*revision)->operation_count();
            result["executable_operations"]=0;
            result["activated"]=false;
            std::cout << boost::json::serialize(result) << '\n';
            return std::cout ? 0 : 1;
        }
        if (options.config.empty() || (options.check_config && diagnostics))
            return fail("Specify --config; choose at most one inspection mode");
        auto settings = quaxis::gateway::load_settings(options.config);
        if (!settings) return fail("Invalid configuration");
        // Проверка конфигурации не создаёт threads, sockets, DB или файлы.
        if (options.check_config) { std::cout << "Configuration OK\n"; return 0; }
        // Сигналы блокируются ДО создания logger/Runtime workers. Signals
        // уничтожается последним: все потоки уже завершены к restore mask.
        const std::array watched{qxs::process::Signal::interrupt,qxs::process::Signal::terminate};
        auto signals = qxs::process::Signals::create(watched);
        if (!signals) return fail("Signal initialization failed");
        qxs::LogOptions log_options;
        log_options.queue_capacity = settings->log_queue;
        auto logs = qxs::LogContext::create(log_options);
        if (!logs) return fail("Log initialization failed");
        qxs::LoggerOptions logger_options;
        logger_options.level = settings->debug_logging ? qxs::LogLevel::debug : qxs::LogLevel::info;
        auto logger = (*logs)->create_logger("gateway.core",logger_options);
        if (!logger) return fail("Logger initialization failed");
        auto app = quaxis::gateway::Application::create(*settings);
        if (!app) return fail("Runtime initialization failed");
        if (auto started = (*app)->start(); !started) return fail("Runtime startup failed");
        (void)logger->log(qxs::LogLevel::info,"foundation_started",
            qxs::PublicText("Core running; catalog and incoming API unavailable"));
        auto snap = (*app)->snapshot();
        if (!snap) return fail("Diagnostics failed");
        print_diagnostics(*snap);
        bool signal_ok = true;
        if (!diagnostics) {
            const auto received = (*signals)->wait();
            signal_ok = received.has_value();
        }
        const auto stopped = (*app)->shutdown();
        const auto final = (*app)->snapshot();
        if (final) print_diagnostics(*final);
        // Уничтожение Runtime до shutdown логгера, чтобы никакие будущие
        // callbacks не могли логировать через закрытый backend.
        app->reset();
        (void)logger->log(stopped ? qxs::LogLevel::info : qxs::LogLevel::error,
            "foundation_stopped",qxs::PublicText("Core lifecycle completed"));
        const auto stats = (*logs)->shutdown();
        if (!signal_ok || !stopped || !final || !std::cout || stats.backend_errors != 0 ||
            stats.final_flush_errors != 0 || stats.dispatch_errors != 0)
            return fail("Core shutdown or diagnostics failed");
        return 0;
    } catch (...) {
        return fail("Gateway failure");
    }
}
