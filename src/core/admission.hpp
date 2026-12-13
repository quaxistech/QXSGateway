#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <cstddef>

namespace quaxis::gateway {
    // Владеющий RAII permit одного управляющего worker. Общий atomic
    // передаётся только доверенным внутренним producers; permit сохраняется
    // до уничтожения задачи, в том числе при отказе submit/cancel.
    class ControlWorkLease final {
    public:
        [[nodiscard]] static std::optional<ControlWorkLease> acquire(std::shared_ptr<std::atomic<bool>> flag) noexcept {
            if(!flag||flag->exchange(true,std::memory_order_acq_rel))return {};
            return ControlWorkLease(std::move(flag));
        }
        ControlWorkLease(ControlWorkLease&& other) noexcept:flag_(std::move(other.flag_)){}
        ControlWorkLease& operator=(ControlWorkLease&& other) noexcept {
            if(this!=&other){release();flag_=std::move(other.flag_);}return *this;
        }
        ControlWorkLease(const ControlWorkLease&)=delete;
        ControlWorkLease& operator=(const ControlWorkLease&)=delete;
        ~ControlWorkLease(){release();}
        void release() noexcept {
            if(auto flag=std::move(flag_))flag->store(false,std::memory_order_release);
        }
    private:
        explicit ControlWorkLease(std::shared_ptr<std::atomic<bool>> flag) noexcept:flag_(std::move(flag)){}
        std::shared_ptr<std::atomic<bool>> flag_;
    };
    // Обычные задачи не занимают последний worker. При единственном
    // worker физический параллелизм невозможен: control имеет precedence
    // между задачами. Никогда не создаём дополнительный pool.
    [[nodiscard]] constexpr std::size_t ordinary_worker_ceiling(std::size_t total,bool control_active) noexcept {
        return total>1?total-1:total==1&&!control_active?1U:0U;
    }
    // Только поток-владелец dispatcher. Выбираем следующий principal по
    // стабильному порядку, а внутри principal — первую принятую работу.
    // Никаких аллокаций при поиске, ни mutex, ни блокировки worker.
    class FairPrincipalOrder final {
    public:
        template<class Iterator,class Ready,class Key>
        [[nodiscard]] Iterator choose(Iterator begin,Iterator end,Ready ready,Key key) const {
            auto first=end,next=end;
            for(auto it=begin;it!=end;++it){
                if(!ready(*it))continue;
                const std::string_view id=key(*it);
                if(first==end||id<std::string_view(key(*first)))first=it;
                if(id>last_&&(next==end||id<std::string_view(key(*next))))next=it;
            }
            return next==end?first:next;
        }
        void dispatched(std::string_view principal){last_.assign(principal);}
    private:
        std::string last_;
    };
}
