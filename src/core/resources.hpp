#pragma once
#include "core/contracts.hpp"
#include <memory>

namespace quaxis::gateway
{
    // Единый логический бюджет, не ограничитель RSS и не биржевой rate limiter.
    struct Resources {
        std::size_t clients = 0;
        std::size_t pending = 0;
        std::size_t bytes = 0;
    };
    enum class ResourceClass { normal, control };
    struct BudgetSnapshot { Resources used; Resources capacity; bool accepting; Resources control_reserve{}; };
    class ResourceBudget final {
        struct State;
    public:
        // Move-only разрешение. При передаче буфера/работы другому владельцу
        // перемещается и lease. Ресурс освобождается ровно один раз.
        class Lease final {
        public:
            ~Lease();
            Lease(Lease&&) noexcept;
            Lease& operator=(Lease&&) noexcept;
            Lease(const Lease&) = delete;
            Lease& operator=(const Lease&) = delete;
            void release() noexcept;
        private:
            friend class ResourceBudget;
            Lease(std::shared_ptr<State>, Resources) noexcept;
            std::shared_ptr<State> state_;
            Resources amount_;
        };
        [[nodiscard]] static qxs::Result<std::unique_ptr<ResourceBudget>> create(const Settings&);
        ResourceBudget(const ResourceBudget&) = delete;
        ResourceBudget& operator=(const ResourceBudget&) = delete;
        ~ResourceBudget();
        [[nodiscard]] qxs::Result<Lease> acquire(Resources,ResourceClass=ResourceClass::normal);
        [[nodiscard]] BudgetSnapshot snapshot() const;
        // Закрытие необратимо; выданные lease остаются валидны до release.
        void close() noexcept;
    private:
        explicit ResourceBudget(std::shared_ptr<State>) noexcept;
        std::shared_ptr<State> state_;
    };
}
