#pragma once
#include "core/contracts.hpp"
#include "access/digest.hpp"
#include <boost/json.hpp>
#include <qxs/crypto.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <set>

namespace quaxis::gateway::access {
    // Идентичность аккаунта стабильна независимо от количества ключей.
    struct Account {
        std::string id, master, exchange, uid, profile;
        Environment environment=Environment::unspecified;
        std::set<std::string,std::less<>> additional_profiles{};
    };
    struct Credential {
        std::string id, account;
        std::uint64_t generation=0;
        std::filesystem::path file;
        std::set<Effect> effects;
        std::shared_ptr<const qxs::crypto::Secret> material; // immutable generation
        bool tax_only=false; // Выделенный ключ Tax API, не торговый ключ.
    };
    struct WithdrawalDestination {
        std::string sub_uid,coin,method,chain,address,tag,inner_type,area_code;
        auto operator<=>(const WithdrawalDestination&) const=default;
    };
    struct Grant {
        std::string operation, account_ref, credential;
        Effect effect=Effect::unspecified;
        // Направленные UID пары для reviewed Bitget transfers, position moves и risk-unit binding.
        // Пустой набор не предоставляет никаких межаккаунтных прав.
        std::set<std::pair<std::string,std::string>> transfer_pairs{};
        // Явные дочерние UID для reviewed master-admin операций Bitget.
        // Пустой набор разрешает только собственный UID (если API допускает self).
        std::set<std::string,std::less<>> target_uids{};
        // Exact per-operation destination allowlist, no wildcard/network fallback.
        std::set<WithdrawalDestination> withdrawal_destinations{};
        // SHA-256 идентификатора целевого API key, никогда не secret/passphrase.
        std::set<std::string,std::less<>> target_key_hashes{};
        std::set<std::string,std::less<>> bybit_bot_ids{};
        bool operator==(const Grant&) const=default;
    };
    struct Identity {
        std::string id;
        std::optional<std::uint32_t> uid;
        std::string token_hash, certificate;
        bool admin=false;
        std::vector<Grant> grants;
        bool observe=false;
    };
    // Transport-level allowlist дополняет, а не заменяет principal ACL.
    // Каталог сокета заранее создаётся оператором (0750/0710, нужный GID).
    struct LocalGroup {
        std::uint32_t gid=0;
        std::vector<std::uint32_t> uids;
        bool operator==(const LocalGroup&) const=default;
    };
    struct Remote {
        std::string address, host, certificate, key, ca;
        std::uint16_t port=0;
        bool operator==(const Remote&) const=default;
    };
    struct Authorization {
        const Account* account=nullptr;
        const Credential* credential=nullptr;
        const Grant* grant=nullptr; // borrowed from immutable Policy
        const Account* master=nullptr;
    };
    // Отдельные registry и store: account/alias никогда не владеют
    // ключевым материалом. Изменяемые контейнеры доступны только parser;
    // опубликованный Policy остаётся immutable snapshot.
    class AccountRegistry final {
    public:
        [[nodiscard]] const Account* find(std::string_view id) const;
        [[nodiscard]] const Account* resolve(std::string_view ref) const;
    private:
        friend class Policy;
        std::map<std::string,Account,std::less<>> accounts_;
        std::map<std::string,std::string,std::less<>> refs_;
    };
    class CredentialStore final {
    public:
        [[nodiscard]] const Credential* find(std::string_view id) const;
        [[nodiscard]] std::expected<qxs::crypto::Secret,Status> copy(const Credential&) const;
    private:
        friend class Policy;
        [[nodiscard]] std::expected<void,Status> load_material();
        std::map<std::string,Credential,std::less<>> credentials_;
    };
    // Снимок конфигурации после строгой проверки. Borrowed указатели не
    // переживают этот объект. Никакой запрос клиента не выбирает credential.
    class Policy final {
    public:
        [[nodiscard]] static std::expected<Policy,Status> parse(std::string_view);
        [[nodiscard]] static std::expected<Policy,Status> load(const std::filesystem::path&);
        [[nodiscard]] const Identity* identify(std::optional<std::uint32_t> uid,
            std::string_view certificate,std::string_view authorization) const;
        [[nodiscard]] const Identity* principal(std::string_view id) const;
        [[nodiscard]] const Account* account_by_id(std::string_view id) const {return accounts_.find(id);}
        [[nodiscard]] std::expected<Authorization,Status> authorize(std::string_view principal,
            const OperationIdentity&,std::string_view account_ref) const;
        [[nodiscard]] bool same_authentication(std::string_view id,const Policy& next) const;
        // Pairwise only; PolicySlot also enforces lifetime bearer ownership.
        [[nodiscard]] bool reload_compatible(const Policy& next) const;
        [[nodiscard]] bool uses_private_or_write() const noexcept;
        [[nodiscard]] const std::string& instance_id() const noexcept {return instance_id_;}
        [[nodiscard]] std::expected<qxs::crypto::Secret,Status> secret(const Credential&) const;
        [[nodiscard]] const std::optional<LocalGroup>& local_group() const noexcept {return local_group_;}
        [[nodiscard]] const std::optional<Remote>& remote() const noexcept {return remote_;}
        [[nodiscard]] const std::map<std::string,Identity,std::less<>>& principals() const noexcept {return principals_;}
    private:
        std::string instance_id_;
        AccountRegistry accounts_;
        CredentialStore credentials_;
        std::map<std::string,Identity,std::less<>> principals_;
        std::optional<LocalGroup> local_group_;
        std::optional<Remote> remote_;
    };

    // Извлечение исходной лексемы params из УЖЕ строго проверенного JSON.
    // Не парсер схемы, не сериализация DOM; decimal bytes остаются прежними.
    [[nodiscard]] std::optional<std::string_view> raw_member(std::string_view json,std::string_view key);
}
