#include "core/application.hpp"
#include <utility>

namespace quaxis::gateway
{
    using qxs::ops::Control;
    Application::Application(Settings settings, std::unique_ptr<ResourceBudget> budget,
        std::unique_ptr<qxs::runtime::Runtime> runtime,std::array<qxs::health::Id,2> dependencies)
        : settings_(settings), created_(Control::Clock::now()), dependencies_(dependencies),
          budget_(std::move(budget)), runtime_(std::move(runtime)) {}
    Application::~Application() = default;
    qxs::Result<std::unique_ptr<Application>> Application::create(const Settings& settings)
    {
        auto budget = ResourceBudget::create(settings);
        if (!budget) return std::unexpected(budget.error());
        qxs::runtime::Options options;
        options.pool = {settings.worker_threads,settings.worker_queue};
        options.rollback_timeout = settings.shutdown_timeout;
        auto runtime = qxs::runtime::Runtime::create(options);
        if (!runtime) return std::unexpected(runtime.error());
        try {
            // Отсутствие каталога и listener — реальные препятствия для
            // readiness. Не делаем успешный startup равным готовности API.
            std::array<qxs::health::Id,2> dependencies{};
            std::size_t next=0;
            for (const char* name : {"api_catalog", "incoming_listener"}) {
                auto id = (*runtime)->health().add({name,qxs::health::Scope::readiness,true,std::nullopt});
                if (!id) return std::unexpected(id.error());
                dependencies[next++]=*id;
                auto marked = (*runtime)->health().report(*id,qxs::health::Status::unhealthy);
                if (!marked) return std::unexpected(marked.error());
            }
            // Hook захватывает невладеющий указатель; адрес объекта бюджета
            // не меняется при переносе unique_ptr в Application.
            auto* resources = budget->get();
            auto registered = (*runtime)->add({"resource_budget",
                [](Control c) { return qxs::ops::check(c); },
                [resources](Control) -> qxs::Result<void> { resources->close(); return {}; },
                [resources](Control) -> qxs::Result<void> { resources->close(); return {}; }});
            if (!registered) return std::unexpected(registered.error());
            return std::unique_ptr<Application>(new Application(settings,std::move(*budget),std::move(*runtime),dependencies));
        } catch (const std::bad_alloc&) {
            return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        }
    }
    qxs::Result<void> Application::start()
    {
        return runtime_->start({Control::Clock::now()+settings_.startup_timeout,{}});
    }
    qxs::Result<void> Application::report_dependencies(bool catalog,bool listener)
    {
        auto mark=[&](std::size_t i,bool ready){return runtime_->health().report(dependencies_[i],ready?qxs::health::Status::healthy:qxs::health::Status::unhealthy);};
        if(auto r=mark(0,catalog);!r)return r;
        return mark(1,listener);
    }
    qxs::Result<void> Application::shutdown()
    {
        // Закрываем даже если Runtime не дошёл до start hook.
        budget_->close();
        return runtime_->shutdown(qxs::concurrency::StopMode::drain,
            {Control::Clock::now()+settings_.shutdown_timeout,{}});
    }
    qxs::Result<Diagnostics> Application::snapshot() const
    {
        auto health = runtime_->health().snapshot();
        if (!health) return std::unexpected(health.error());
        return Diagnostics{std::move(*health), runtime_->pool().statistics(),
            runtime_->scheduler().statistics(),budget_->snapshot(),
            std::chrono::duration_cast<std::chrono::milliseconds>(Control::Clock::now()-created_)};
    }
}
