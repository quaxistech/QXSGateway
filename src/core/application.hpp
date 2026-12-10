#pragma once
#include "core/resources.hpp"
#include <qxs/runtime.hpp>

namespace quaxis::gateway
{
    struct Diagnostics {
        qxs::health::Snapshot health;
        qxs::concurrency::PoolStatistics workers;
        qxs::concurrency::SchedulerStatistics scheduler;
        BudgetSnapshot resources;
        std::chrono::milliseconds uptime;
    };
    // Владелец прикладной композиции. create/start/shutdown/destructor и
    // snapshot вызываются управляющим потоком; отдельного state machine
    // поверх QXSLib Runtime не создаём.
    class Application final {
    public:
        [[nodiscard]] static qxs::Result<std::unique_ptr<Application>> create(const Settings&);
        Application(const Application&) = delete;
        Application& operator=(const Application&) = delete;
        ~Application();
        [[nodiscard]] qxs::Result<void> start();
        [[nodiscard]] qxs::Result<void> shutdown();
        [[nodiscard]] qxs::Result<Diagnostics> snapshot() const;
    private:
        Application(Settings, std::unique_ptr<ResourceBudget>,
                    std::unique_ptr<qxs::runtime::Runtime>);
        const Settings settings_;
        const qxs::ops::Control::Clock::time_point created_;
        std::unique_ptr<ResourceBudget> budget_;
        // Порядок уничтожения обратный: Runtime завершает callbacks до
        // освобождения бюджета, на который ссылается lifecycle hook.
        std::unique_ptr<qxs::runtime::Runtime> runtime_;
    };
}
