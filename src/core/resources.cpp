#include "core/resources.hpp"
#include <mutex>
#include <utility>

namespace quaxis::gateway
{
    struct ResourceBudget::State {
        explicit State(Resources cap) : capacity(cap) {}
        std::mutex mutex;
        const Resources capacity;
        Resources used;
        bool accepting = true;
    };
    ResourceBudget::Lease::Lease(std::shared_ptr<State> s, Resources amount) noexcept
        : state_(std::move(s)), amount_(amount) {}
    ResourceBudget::Lease::~Lease() { release(); }
    ResourceBudget::Lease::Lease(Lease&& other) noexcept
        : state_(std::move(other.state_)), amount_(other.amount_) {}
    ResourceBudget::Lease& ResourceBudget::Lease::operator=(Lease&& other) noexcept
    {
        if (this != &other) {
            release(); state_ = std::move(other.state_); amount_ = other.amount_;
        }
        return *this;
    }
    void ResourceBudget::Lease::release() noexcept
    {
        if (!state_) return;
        // Локальная ссылка удерживает mutex живым до выхода из lock_guard,
        // даже если владелец бюджета уже уничтожен.
        auto state = std::move(state_);
        const std::lock_guard lock(state->mutex);
        state->used.clients -= amount_.clients;
        state->used.pending -= amount_.pending;
        state->used.bytes -= amount_.bytes;
    }
    ResourceBudget::ResourceBudget(std::shared_ptr<State> s) noexcept : state_(std::move(s)) {}
    ResourceBudget::~ResourceBudget() { close(); }
    qxs::Result<std::unique_ptr<ResourceBudget>> ResourceBudget::create(const Settings& s)
    {
        if (auto v = validate(s); !v) return std::unexpected(v.error());
        try {
            auto state = std::make_shared<State>(Resources{s.limits.clients,
                s.limits.pending_requests, s.limits.buffer_bytes});
            return std::unique_ptr<ResourceBudget>(new ResourceBudget(std::move(state)));
        } catch (const std::bad_alloc&) {
            return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        }
    }
    qxs::Result<ResourceBudget::Lease> ResourceBudget::acquire(Resources n)
    {
        if (n.clients == 0 && n.pending == 0 && n.bytes == 0)
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        const std::lock_guard lock(state_->mutex);
        if (!state_->accepting)
            return std::unexpected(std::make_error_code(std::errc::operation_canceled));
        auto& used = state_->used;
        const auto& cap = state_->capacity;
        // Сравнение через остаток не переполняет size_t. Все три ресурса
        // резервируются атомарно под одним mutex, либо не резервируется ни один.
        if (n.clients > cap.clients - used.clients || n.pending > cap.pending - used.pending ||
            n.bytes > cap.bytes - used.bytes)
            return std::unexpected(std::make_error_code(std::errc::no_buffer_space));
        used.clients += n.clients; used.pending += n.pending; used.bytes += n.bytes;
        return Lease(state_, n);
    }
    BudgetSnapshot ResourceBudget::snapshot() const
    {
        const std::lock_guard lock(state_->mutex);
        return {state_->used, state_->capacity, state_->accepting};
    }
    void ResourceBudget::close() noexcept
    {
        const std::lock_guard lock(state_->mutex);
        state_->accepting = false;
    }
}
