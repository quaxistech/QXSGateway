#pragma once

#include "catalog/catalog.hpp"
#include <initializer_list>

namespace quaxis::gateway::catalog
{
    // Правило wire envelope задаётся доверенным кодом адаптера, а не
    // произвольным полем JSON каталога и не параметром клиента.
    enum class CodeType { string, integer };
    struct EnvelopeRule {
        std::string code_field;
        CodeType code_type;
        // nullopt: HTTP status определяет класс ответа, поле содержит код
        // ошибки только на неуспешном HTTP. Иначе поле обязательно и его
        // точное значение определяет success/exchange_error на HTTP 2xx.
        std::optional<std::string> success_code;
        bool operator==(const EnvelopeRule&) const = default;
    };
    enum class ResponseKind { success, exchange_error, http_error, malformed };

    struct Classification {
        ResponseKind kind = ResponseKind::malformed;
        // Только исходный код биржи, без преобразования в Gateway Status.
        // Для HTTP-ошибки код может отсутствовать; RAW остаётся у вызывающего.
        std::optional<std::string> exchange_code;
    };

    // Функция не сериализует DOM и не определяет delivery/retry. payload —
    // результат строгого JSON parse или nullptr при отсутствии валидного JSON.
    [[nodiscard]] Classification classify_response(const EnvelopeRule&, unsigned http_status,
        const boost::json::value* payload);

    struct AdapterDefinition {
        Trust trust;
        std::map<std::string, EnvelopeRule, std::less<>> envelopes;
    };

    // Статическая регистрация — обычные C++ значения с ownership. После create
    // реестр неизменяем, нет dlopen, callback из JSON, глобального mutable state.
    class Registry final {
    public:
        using Entries = std::map<std::string, AdapterDefinition, std::less<>>;
        [[nodiscard]] static std::expected<Registry, LoadError> create(
            std::vector<AdapterDefinition> definitions);
        [[nodiscard]] const AdapterDefinition* find(std::string_view exchange) const noexcept;
        [[nodiscard]] const Entries& entries() const noexcept { return entries_; }
    private:
        explicit Registry(Entries entries) : entries_(std::move(entries)) {}
        Entries entries_;
    };

    // Держит именно ту ревизию, внутри которой расположен borrowed pointer.
    // Поэтому результат resolve можно перенести в будущую HTTP очередь,
    // даже если общий снимок был заменён во время выполнения запроса.
    struct ResolvedOperation {
        Revision::Ptr revision;
        const Operation* operation;
        EnvelopeRule envelope;
    };

    struct ResolvedStream {
        Revision::Ptr revision;
        const StreamDescriptor* descriptor;
    };
    struct ResolvedRpc { Revision::Ptr revision; const RpcDescriptor* descriptor; };
    class MultiRevision final {
    public:
        using Ptr = std::shared_ptr<const MultiRevision>;
        using Outcome = std::expected<Ptr, LoadError>;
        [[nodiscard]] std::size_t exchange_count() const noexcept { return revisions_.size(); }
        [[nodiscard]] std::size_t operation_count() const noexcept;
        [[nodiscard]] std::size_t rpc_count() const noexcept;
        [[nodiscard]] std::optional<ResolvedRpc> resolve_rpc(std::string_view id) const;
        [[nodiscard]] std::size_t stream_count() const noexcept;
        [[nodiscard]] std::size_t protocol_profile_count() const noexcept;
        [[nodiscard]] std::optional<ResolvedStream> resolve_stream(std::string_view id) const;
        [[nodiscard]] Revision::Ptr exchange(std::string_view name) const noexcept;
        [[nodiscard]] std::optional<ResolvedOperation> resolve(std::string_view id) const;
    private:
        friend class MultiStore;
        using Revisions = std::map<std::string, Revision::Ptr, std::less<>>;
        using Envelopes = std::map<std::string,
            std::map<std::string, EnvelopeRule, std::less<>>, std::less<>>;
        MultiRevision(Revisions revisions, Envelopes envelopes)
            : revisions_(std::move(revisions)), envelopes_(std::move(envelopes)) {}
        Revisions revisions_;
        Envelopes envelopes_;
    };

    class MultiStore final {
    public:
        explicit MultiStore(Registry registry) : registry_(std::move(registry)) {}
        [[nodiscard]] MultiRevision::Ptr snapshot() const noexcept;
        // Начальная загрузка требует ВСЕХ зарегистрированных каталогов.
        // Нельзя публиковать частичный набор или повторно вызвать initialize.
        [[nodiscard]] MultiRevision::Outcome initialize(const std::filesystem::path& exchanges_root);
        // Выбор обновляемых бирж явный и производится доверенным оператором.
        // Остальные каталоги сохраняются по shared_ptr, не читаются с диска.
        // Для выбранных ревизия обязана измениться и быть совместимой.
        // Все выбранные каталоги публикуются одним CAS или ни один.
        [[nodiscard]] MultiRevision::Outcome reload(const std::filesystem::path& exchanges_root,
            std::span<const std::string_view> changed);
        // Подготовка immutable снимка для внешнего владельца runtime.
        // Не публикует его и не меняет current_; прежние revision IDs
        // сохраняют именно прежние объекты (изменение без bump не активируется).
        [[nodiscard]] MultiRevision::Outcome prepare_replacement(
            const std::filesystem::path& exchanges_root,MultiRevision::Ptr previous) const;
    private:
        [[nodiscard]] MultiRevision::Outcome publish(MultiRevision::Ptr previous,
            MultiRevision::Revisions revisions, MultiRevision::Envelopes envelopes);
        const Registry registry_;
        std::atomic<MultiRevision::Ptr> current_{};
    };
}
