#pragma once
#include "execution/http_engine.hpp"
#include <boost/json.hpp>
#include <mutex>
#include <qxs/crypto.hpp>

namespace quaxis::gateway::execution {
    // Доверенный профиль (не принимается из IPC). Один клиент — одна
    // MCP-сессия, без автоматического вызова обнаруженных инструментов.
    struct McpProfile {
        std::string exchange, profile, origin, path, revision;
        std::vector<std::string> versions;
        std::vector<catalog::QuotaCharge> rates;
        std::size_t max_bytes=4U*1024U*1024U, max_tools=1024, max_pages=32;
    };
    struct McpApprovedTool {
        // Полный проверенный descriptor, включая annotations/schemas.
        boost::json::object descriptor;
    };
    // Аннотации JSON Schema не являются ограничениями валидации. Сохраняем
    // оригинальный descriptor для exact review; projection только для проверки.
    [[nodiscard]] boost::json::value mcp_validation_schema(const boost::json::value&);
    struct McpFailure {
        Status status;
        DeliveryState delivery=DeliveryState::not_sent;
        unsigned http_status=0;
        std::optional<std::int64_t> rpc_error;
    };
    template<class T> using McpResult=std::expected<T,McpFailure>;
    class McpClient final {
    public:
        using DispatchGuard=std::function<bool(const std::function<bool()>&)>;
        McpClient(McpProfile, Transport&, std::shared_ptr<RateLimiter>, std::string egress, DispatchGuard={});
        McpClient(const McpClient&)=delete;
        McpClient& operator=(const McpClient&)=delete;
        // Токен получен оператором через подтверждённый OAuth flow.
        [[nodiscard]] McpResult<void> set_bearer(qxs::crypto::Secret);
        [[nodiscard]] McpResult<std::string> initialize(Clock::time_point,std::stop_token={});
        [[nodiscard]] McpResult<std::vector<boost::json::object>> discover(Clock::time_point,std::stop_token={});
        // RAW: исходное коррелированное JSON-RPC сообщение, без пересериализации.
        // Для SSE это data payload после нормативного снятия SSE framing.
        // При ошибке схемы/tool error сохраняется только однозначно связанный ответ.
        // При отсутствии ответа, неверной корреляции или запрете dispatch — пусто.
        [[nodiscard]] McpResult<boost::json::object> call_tool(const McpApprovedTool&,const boost::json::object&,Clock::time_point,std::stop_token={},std::string* raw_reply=nullptr);
        [[nodiscard]] McpResult<void> close(Clock::time_point,std::stop_token={});
    private:
        McpResult<WireResponse> send(catalog::Method,std::string,Clock::time_point,std::stop_token);
        McpResult<boost::json::object> request(std::string_view,boost::json::object,Clock::time_point,std::stop_token,std::string* raw_reply=nullptr);
        void invalidate() noexcept;
        DispatchGuard guard_;
        McpProfile profile_;
        Transport& transport_;
        std::shared_ptr<RateLimiter> limiter_;
        QuotaContext quota_;
        std::mutex mutex_;
        std::string version_,session_;
        std::optional<qxs::crypto::Secret> bearer_;
        std::uint64_t next_=1;
        bool initialized_=false, invalidated_=true, bearer_required_=false;
        std::map<std::string,boost::json::object,std::less<>> tools_;
    };
}
