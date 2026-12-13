#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quaxis::gateway::execution {
    // Время жизни выданного провайдером разрешения всегда монотонное.
    // Секреты не являются частью ключа session pool или диагностических ID.
    // Объект существует только до admission TLS Upgrade. Владение wire
    // bytes после admission переходит в QXS::websocket::Request.
    struct WsUpgradeGrant {
        std::string suffix;
        std::vector<std::pair<std::string,std::string>> headers;
        std::chrono::steady_clock::time_point expires{};
    };

    namespace upgrade_detail {
        [[nodiscard]] inline bool unreserved(char c) noexcept {
            return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                c=='-'||c=='_'||c=='.'||c=='~';
        }
        [[nodiscard]] inline char lower(char c) noexcept {
            return c>='A'&&c<='Z'?static_cast<char>(c-'A'+'a'):c;
        }
        [[nodiscard]] inline bool iequal(std::string_view a,std::string_view b) noexcept {
            return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),
                [](char x,char y){return lower(x)==lower(y);});
        }
        [[nodiscard]] inline bool istarts(std::string_view value,std::string_view prefix) noexcept {
            return value.size()>=prefix.size()&&iequal(value.substr(0,prefix.size()),prefix);
        }
        [[nodiscard]] inline bool header_name(std::string_view name) noexcept {
            if(name.empty()||name.size()>256||!std::ranges::all_of(name,[](char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                    std::string_view("!#$%&'*+-.^_`|~").find(c)!=std::string_view::npos;
            }))return false;
            for(const auto blocked:{"host","connection","upgrade","content-length","transfer-encoding",
                "expect","trailer","te","keep-alive","cookie","set-cookie","content-type"})
                if(iequal(name,blocked))return false;
            return !istarts(name,"sec-websocket-")&&!istarts(name,"proxy-");
        }
    }

    // Только дополнительный безопасный сегмент пути или query, но никогда
    // абсолютный URL, authority, произвольный путь, fragment, escape или
    // traversal. Конкретный адаптер формирует suffix по reviewed контракту.
    // Более сложный wire format требует явного расширения этого правила.
    [[nodiscard]] inline bool valid_upgrade_suffix(std::string_view suffix) noexcept {
        if(suffix.empty())return true;
        if(suffix.size()>4096)return false;
        if(suffix.front()=='/'){
            auto segment=suffix.substr(1);
            return !segment.empty()&&segment!="."&&segment!=".."&&
                std::ranges::all_of(segment,upgrade_detail::unreserved);
        }
        if(suffix.front()!='?'||suffix.size()==1)return false;
        auto query=suffix.substr(1);
        while(!query.empty()){
            const auto next=query.find('&');
            const auto field=query.substr(0,next);
            const auto eq=field.find('=');
            if(eq==field.npos||eq==0||eq+1==field.size()||
                !std::ranges::all_of(field.substr(0,eq),upgrade_detail::unreserved)||
                !std::ranges::all_of(field.substr(eq+1),upgrade_detail::unreserved))return false;
            if(next==query.npos)return true;
            query.remove_prefix(next+1);
        }
        return false;
    }

    [[nodiscard]] inline bool valid_upgrade_grant(const WsUpgradeGrant& grant,
        std::chrono::steady_clock::time_point now) noexcept {
        using namespace std::chrono_literals;
        // Ограничиваем TTL до 24h, а также минимальный остаток для Upgrade.
        if(grant.expires<=now||grant.expires-now<1s||grant.expires-now>24h||
            !valid_upgrade_suffix(grant.suffix)||grant.headers.size()>64||
            (grant.suffix.empty()&&grant.headers.empty()))return false;
        std::size_t total=0;
        for(std::size_t i=0;i<grant.headers.size();++i){
            const auto& [name,value]=grant.headers[i];
            if(!upgrade_detail::header_name(name)||value.empty()||value.size()>4096||
                value.front()==' '||value.back()==' '||!std::ranges::all_of(value,[](char c){return c>=' '&&c<='~';}))return false;
            total+=name.size()+value.size()+4U;
            if(total>8192)return false;
            for(std::size_t j=0;j<i;++j)if(upgrade_detail::iequal(name,grant.headers[j].first))return false;
        }
        return true;
    }

    // После запуска side-effect provider и до admission физического Upgrade
    // ошибка/timeout могут оставить неизвестный результат выдачи credentials.
    // Не выдаём новую команду автоматически. После принятого Upgrade обычное
    // восстановление/плановая ротация остаются разрешёнными по контракту.
    [[nodiscard]] constexpr bool requires_explicit_provision_recovery(
        bool physical_admitted,bool provider_invoked,bool has_side_effects) noexcept {
        return !physical_admitted&&provider_invoked&&has_side_effects;
    }

    // Отдельное вычисление soft renewal. Старое разрешение никогда не
    // продлевается получением ACK или медленным DNS/Upgrade. После границы
    // scheduler закрывает старое поколение, а не переиспользует token.
    [[nodiscard]] inline std::chrono::steady_clock::time_point renewal_at(
        std::chrono::steady_clock::time_point issued,
        std::chrono::steady_clock::time_point expires) noexcept {
        using namespace std::chrono_literals;
        if(expires<=issued)return issued;
        const auto ttl=expires-issued;
        const auto margin=std::min(ttl/10,std::chrono::duration_cast<std::chrono::steady_clock::duration>(5s));
        return expires-margin;
    }
}
