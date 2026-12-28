#include "exchanges/bybit/account_inspection.hpp"

#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/rest_signing.hpp"
#include "execution/http_response.hpp"
#include <algorithm>
#include <array>
#include <qxs/json.hpp>
#include <openssl/crypto.h>

namespace quaxis::gateway::bybit {
    namespace {
        using namespace std::chrono_literals;
        namespace ex=execution;
        namespace bj=boost::json;
        using Wall=std::chrono::system_clock;
        constexpr std::string_view origin="https://api.bybit.com";
        constexpr std::size_t limit=65536;

        void wipe(std::string& value) {
            OPENSSL_cleanse(value.data(),value.size());
        }

        ex::WireOutcome exchange(ex::Transport& transport,const catalog::PreparedHttp& request) {
            std::promise<ex::WireOutcome> completion;
            auto future=completion.get_future();
            const auto deadline=ex::Clock::now()+5s;
            auto accepted=transport.send(request,deadline,{},
                [completion=std::move(completion)](ex::WireOutcome response) mutable {
                    completion.set_value(std::move(response));
                });
            if (!accepted) return std::unexpected(accepted.error());
            if (future.wait_until(deadline)!=std::future_status::ready)
                return std::unexpected(ex::WireFailure{Status::timeout});
            return future.get();
        }

        ex::Inspected inspect(ex::Transport& transport,const catalog::ResolvedOperation& operation,
            const catalog::PreparedHttp& request) {
            const auto sent=ex::Clock::now();
            const auto started=Wall::now();
            auto raw=exchange(transport,request);
            return ex::inspect_response(operation,std::move(raw),limit,sent,ex::Clock::now(),started,Wall::now());
        }

        struct WipeHeaders {
            catalog::PreparedHttp& request;
            ~WipeHeaders(){for (auto& header:request.headers) wipe(header.second);}
        };

        std::expected<void,Status> sign(catalog::PreparedHttp& request,qxs::crypto::ByteView credential,
            const ex::TimeSample& sample) {
            if (ex::Clock::now()-sample.observed>20s) return std::unexpected(Status::unavailable);
            const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(Wall::now().time_since_epoch()).count();
            auto fields=sign_rest(request,credential,{now+sample.offset_ms,sample.uncertainty});
            if (!fields) return std::unexpected(fields.error());
            request.headers=std::move(fields->headers);
            return {};
        }

        bool granted(const bj::object& permissions,std::string_view group,std::string_view name) {
            const auto* entry=permissions.if_contains(group);
            const auto* items=entry?entry->if_array():nullptr;
            return items&&std::ranges::any_of(*items,[&](const auto& value) {
                return value.is_string()&&std::string_view(value.as_string())==name;
            });
        }

        bool valid_permissions(const bj::object& permissions,std::string_view group) {
            const auto* entry=permissions.if_contains(group);
            return !entry||(entry->is_array()&&std::ranges::all_of(entry->as_array(),
                [](const auto& value){return value.is_string();}));
        }

        std::expected<AccountEvidence,Status> claims(const catalog::ResolvedOperation& operation,ex::WireOutcome result) {
            if (!result) return std::unexpected(result.error().status);
            struct WipeResponse {std::string& raw;~WipeResponse(){wipe(raw);}} cleanup{result->body};
            if (result->status==429) return std::unexpected(Status::rate_limited);
            if (result->status!=200) return std::unexpected(Status::auth_failed);
            qxs::JsonLimits limits;
            limits.max_bytes=limit;
            limits.max_depth=12;
            const auto parsed=qxs::parse_json(result->body,limits);
            const auto* envelope=parsed?parsed->if_object():nullptr;
            const auto* code=envelope?envelope->if_contains("retCode"):nullptr;
            if (!code||!code->is_int64()) return std::unexpected(Status::schema_mismatch);
            if (code->as_int64()!=0) return std::unexpected(Status::auth_failed);
            if (operation.revision->validate_response(operation.operation->identity.id,"success",*parsed)!=catalog::Verdict::valid)
                return std::unexpected(Status::schema_mismatch);
            const auto* item=envelope?envelope->if_contains("result"):nullptr;
            const auto* data=item?item->if_object():nullptr;
            if (!data) return std::unexpected(Status::schema_mismatch);
            const auto* uid=data->if_contains("userID");
            const auto* parent=data->if_contains("parentUid");
            const auto* read_only=data->if_contains("readOnly");
            const auto* master=data->if_contains("isMaster");
            const auto* uta=data->if_contains("uta");
            const auto* permission_item=data->if_contains("permissions");
            const auto* permissions=permission_item?permission_item->if_object():nullptr;
            if (!uid||(!uid->is_uint64()&&(!uid->is_int64()||uid->as_int64()<=0))||
                !parent||!parent->is_string()||!read_only||!read_only->is_int64()||
                (read_only->as_int64()!=0&&read_only->as_int64()!=1)||!master||!master->is_bool()||
                !uta||!uta->is_int64()||uta->as_int64()!=1||!permissions||
                !valid_permissions(*permissions,"ContractTrade")||!valid_permissions(*permissions,"Wallet"))
                return std::unexpected(Status::schema_mismatch);
            const auto child=std::to_string(uid->to_number<std::uint64_t>());
            const std::string_view parent_uid=parent->as_string();
            if (master->as_bool()||child=="0"||parent_uid.empty()||parent_uid.size()>20||
                parent_uid.front()=='0'||parent_uid==child||
                !std::ranges::all_of(parent_uid,[](char c){return c>='0'&&c<='9';}))
                return std::unexpected(Status::access_denied);
            return AccountEvidence{child,std::string(parent_uid),read_only->as_int64()==1,
                granted(*permissions,"ContractTrade","Order"),granted(*permissions,"ContractTrade","Position"),
                granted(*permissions,"Wallet","SubMemberTransferList"),granted(*permissions,"Wallet","Withdraw"),{}};
        }

        std::vector<std::string> account_schema_diagnostics(std::string_view raw) {
            std::vector<std::string> fields;
            const auto response=qxs::parse_json(raw);
            const auto* envelope=response?response->if_object():nullptr;
            if (!envelope) return {"envelope"};
            const auto check=[&](const bj::object& object,const char* key,bj::kind type) {
                const auto* value=object.if_contains(key);
                if (!value||value->kind()!=type) fields.emplace_back(key);
            };
            check(*envelope,"retMsg",bj::kind::string);
            if (envelope->contains("retExtInfo")) check(*envelope,"retExtInfo",bj::kind::object);
            if (envelope->contains("time")) check(*envelope,"time",bj::kind::int64);
            const auto* result=envelope->if_contains("result");
            const auto* data=result?result->if_object():nullptr;
            if (!data) {
                fields.emplace_back("result");
            } else {
                check(*data,"unifiedMarginStatus",bj::kind::int64);
                check(*data,"marginMode",bj::kind::string);
                check(*data,"updatedTime",bj::kind::string);
                if (data->contains("isMasterTrader")) check(*data,"isMasterTrader",bj::kind::bool_);
                if (data->contains("spotHedgingStatus")) check(*data,"spotHedgingStatus",bj::kind::string);
            }
            return fields;
        }

        std::vector<ReadEvidence> verify(const catalog::MultiRevision& catalogs,ex::Transport& transport,
            qxs::crypto::ByteView credential,const ex::TimeSample& clock,const AccountEvidence& account) {
            struct Probe {std::string_view id,path;std::string params;};
            const std::array probes{
                Probe{"bybit.v5.account.account-info","/v5/account/info","{}"},
                Probe{"bybit.v5.account.wallet-balance","/v5/account/wallet-balance",R"({"accountType":"UNIFIED","coin":"USDT"})"},
                Probe{"bybit.v5.position.position","/v5/position/list",R"({"category":"linear","settleCoin":"USDT","limit":50})"},
                Probe{"bybit.v5.order.open-order","/v5/order/realtime",R"({"category":"linear","settleCoin":"USDT","openOnly":0,"limit":20})"},
                Probe{"bybit.v5.order.order-list","/v5/order/history",R"({"category":"linear","settleCoin":"USDT","limit":20})"},
                Probe{"bybit.v5.order.execution","/v5/execution/list",R"({"category":"linear","settleCoin":"USDT","limit":20})"},
                Probe{"bybit.v5.asset.balance.account-coin-balance","/v5/asset/transfer/query-account-coin-balance",
                    bj::serialize(bj::object{{"toMemberId",account.parent_uid},{"accountType","UNIFIED"},
                        {"toAccountType","FUND"},{"coin","USDT"},{"withTransferSafeAmount",1}})},
            };
            std::vector<ReadEvidence> evidence;
            evidence.reserve(probes.size());
            access::PrivateContracts contracts;
            register_private_rest(contracts);
            bool cooldown=false;
            for (const auto& probe:probes) {
                if (cooldown) {
                    evidence.push_back({std::string(probe.id),Status::rate_limited,0,{},{}});
                    continue;
                }
                ReadEvidence result{std::string(probe.id),Status::config_error,0,{},{}};
                const auto operation=catalogs.resolve(probe.id);
                const auto contract=contracts.find(probe.id);
                if (operation&&contract!=contracts.end()) {
                    auto request=catalog::prepare_private_http(*operation->revision,probe.id,probe.params);
                    if (request&&request->origin==origin&&request->path==probe.path&&request->method==catalog::Method::get) {
                        if (auto signed_request=sign(*request,credential,clock);signed_request) {
                            WipeHeaders cleanup{*request};
                            auto outcome=inspect(transport,*operation,*request);
                            result.status=outcome.result.status;
                            result.http_status=outcome.result.http_status;
                            cooldown=outcome.banned||outcome.cooldown.has_value()||result.status==Status::rate_limited;
                            if (outcome.result.payload) {
                                const auto& payload=*outcome.result.payload;
                                const std::string_view code=payload.exchange_code?std::string_view(*payload.exchange_code):std::string_view{};
                                if (!code.empty()&&code.size()<=12&&
                                    std::ranges::all_of(code,[](char c){return (c>='0'&&c<='9')||c=='-';}))
                                    result.exchange_code.assign(code);
                                if (result.status==Status::schema_mismatch&&probe.id=="bybit.v5.account.account-info")
                                    result.incompatible_fields=account_schema_diagnostics(payload.raw);
                            }
                            if (result.status==Status::ok&&contract->second.authorize_response) {
                                // Bybit documents memberId for master keys. The bound child
                                // is the implicit source when a subaccount key signs the probe.
                                request->query.insert(0,"memberId="+account.uid+"&");
                                if (!contract->second.authorize_response(*request,outcome)) result.status=Status::schema_mismatch;
                            }
                        } else result.status=signed_request.error();
                    }
                }
                evidence.push_back(std::move(result));
            }
            return evidence;
        }
    }

    std::expected<AccountEvidence,Status> inspect_subaccount(const catalog::MultiRevision& catalog_set,
        execution::Transport& transport,qxs::crypto::ByteView credential,std::optional<AccountScope> approved_scope) {
        const auto time=catalog_set.resolve("bybit.v5.market.time");
        const auto identity=catalog_set.resolve("bybit.v5.user.apikey-info");
        if (!time||!identity) return std::unexpected(Status::config_error);
        auto clock=catalog::prepare_public_http(*time->revision,time->operation->identity.id,"{}");
        auto request=catalog::prepare_private_http(*identity->revision,identity->operation->identity.id,"{}");
        if (!clock||!request||clock->origin!=origin||request->origin!=origin||
            clock->method!=catalog::Method::get||request->method!=catalog::Method::get||
            clock->path!="/v5/market/time"||request->path!="/v5/user/query-api"||!request->query.empty())
            return std::unexpected(Status::config_error);
        const auto time_result=inspect(transport,*time,*clock).result;
        if (time_result.status!=Status::ok) return std::unexpected(time_result.status);
        if (!time_result.payload||!time_result.payload->server_time) return std::unexpected(Status::unavailable);
        const auto& sample=*time_result.payload->server_time;
        if (auto signed_request=sign(*request,credential,sample);!signed_request)
            return std::unexpected(signed_request.error());
        WipeHeaders cleanup{*request};
        auto evidence=claims(*identity,exchange(transport,*request));
        if (evidence&&approved_scope) {
            if (evidence->uid!=approved_scope->uid||evidence->parent_uid!=approved_scope->parent_uid)
                return std::unexpected(Status::access_denied);
            evidence->reads=verify(catalog_set,transport,credential,sample,*evidence);
        }
        return evidence;
    }
}
