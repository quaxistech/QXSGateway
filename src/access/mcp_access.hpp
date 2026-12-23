#pragma once
#include "access/private_execution.hpp"
#include "execution/mcp_client.hpp"

namespace quaxis::gateway::access {
    // Утверждённый оператором контракт. Не загружается из discovery,
    // ответа модели или клиентского запроса. Для multiplexer tools
    // обязательны точные значения selector-полей, проверенные оператором.
    struct McpContract {
        OperationIdentity identity;
        execution::McpApprovedTool tool;
        boost::json::object fixed_arguments;
        boost::json::object request_schema,success_schema;
        std::optional<catalog::Schemas> action_schemas;
        std::string proof_operation;
        boost::json::object proof_arguments;
        std::vector<std::string> uid_path;
    };
    struct McpContracts {
        std::string issuer;
        std::map<std::string,McpContract,std::less<>> operations;
        [[nodiscard]] static std::expected<McpContracts,Status> parse(std::string_view,std::string_view revision);
        [[nodiscard]] static std::expected<McpContracts,Status> load(const std::filesystem::path&,std::string_view revision);
        [[nodiscard]] const McpContract* find(std::string_view id) const;
    };
    // Разбор локального защищённого OAuth bundle для discovery без tool calls.
    [[nodiscard]] std::expected<qxs::crypto::Secret,Status> agent_bearer(
        qxs::crypto::ByteView,std::string_view issuer,std::string_view uid,execution::Clock::time_point deadline);
    struct McpInvocation {
        std::shared_ptr<const Policy> admitted;
        std::string principal, account_ref, command_id, operation;
        boost::json::object arguments;
    };
    // Выполняется только на bounded application worker. Общий Transport,
    // RateLimiter, PolicySlot и CommandJournal. Никогда не dispatch из discovery.
    [[nodiscard]] PrivateResult execute_mcp(const McpContracts&,const McpInvocation&,PolicySlot&,
        execution::Transport&,std::shared_ptr<execution::RateLimiter>,CommandJournal*,qxs::ops::Control,
        std::size_t response_limit);
    // Перед раскрытием результата повторно проверяются primary и proof grants.
    [[nodiscard]] bool mcp_authorized(const McpContracts&,const McpContract&,PolicySlot&,
        const Policy&,std::string_view principal,std::string_view ref);
}
