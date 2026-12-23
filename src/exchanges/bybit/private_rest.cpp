#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/rest_signing.hpp"
#include "exchanges/bybit/reviewed_rest.hpp"
#include <qxs/json.hpp>

namespace quaxis::gateway::bybit {
    namespace {
        using namespace std::chrono_literals;
        using Claims=std::set<std::string,std::less<>>;
        constexpr std::string_view proof_id="bybit.v5.user.apikey-info";
        constexpr std::string_view proof_path="/v5/user/query-api";

        std::expected<Claims,Status> prove_account(const access::Account& account,const access::Account& master,
            const execution::HttpResult& result) {
            if (result.status!=Status::ok||!result.payload||!result.payload->json_valid)
                return std::unexpected(Status::auth_failed);
            qxs::JsonLimits limits;
            limits.max_bytes=65536;
            limits.max_depth=12;
            const auto response=qxs::parse_json(result.payload->raw,limits);
            const auto* envelope=response?response->if_object():nullptr;
            const auto* data=envelope?envelope->if_contains("result"):nullptr;
            const auto* row=data?data->if_object():nullptr;
            if (!row) return std::unexpected(Status::auth_failed);
            const auto* uid=row->if_contains("userID");
            const auto* read_only=row->if_contains("readOnly");
            const auto* uta=row->if_contains("uta");
            const auto* is_master=row->if_contains("isMaster");
            const auto* parent=row->if_contains("parentUid");
            if (!uid||(!uid->is_uint64()&&(!uid->is_int64()||uid->as_int64()<=0))||
                !read_only||!read_only->is_int64()||(read_only->as_int64()!=0&&read_only->as_int64()!=1)||
                !uta||!uta->is_int64()||uta->as_int64()!=1||
                !is_master||!is_master->is_bool()||!parent||!parent->is_string())
                return std::unexpected(Status::auth_failed);
            const auto expected_uid=std::to_string(uid->to_number<std::uint64_t>());
            const bool master_key=account.id==master.id;
            if (expected_uid!=account.uid||read_only->as_int64()!=1||
                is_master->as_bool()!=master_key||
                std::string_view(parent->as_string())!=(master_key?"0":std::string_view(master.uid)))
                return std::unexpected(Status::access_denied);
            return Claims{"uta-read"};
        }
    }

    void register_private_rest(access::PrivateContracts& contracts) {
        for (const auto& operation:signed_reads) {
            // Policy may grant the proof as a guard, but it is never a
            // client-callable operation: the provider may echo the API key.
            if (operation.id==proof_id) continue;
            access::PrivateContract contract;
            contract.operation=operation.id;
            contract.exchange="bybit";
            contract.profile="v5";
            contract.revision=revision;
            contract.auth="bybit-rest-v5";
            contract.effect=Effect::read;
            contract.environment=Environment::live;
            contract.path=operation.path;
            contract.time_profile="v5";
            contract.time_operation="bybit.v5.market.time";
            contract.max_sample_age=20s;
            // Локальный допуск медленного образца /v5/market/time. Окно Bybit
            // остаётся авторитетом: timestamp вне server_time+1000 даёт 10002.
            contract.max_uncertainty=5s;
            contract.sign=sign_rest;
            contract.binding=access::AccountProofRule{std::string(proof_id),std::string(proof_path),
                operation.permission,prove_account};
            contracts.emplace(operation.id,std::move(contract));
        }
    }
}
