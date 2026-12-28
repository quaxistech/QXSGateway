#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/rest_signing.hpp"
#include "exchanges/bybit/reviewed_rest.hpp"
#include <qxs/json.hpp>
#include <algorithm>
#include <charconv>

namespace quaxis::gateway::bybit {
    namespace {
        using namespace std::chrono_literals;
        using Claims=std::set<std::string,std::less<>>;
        constexpr std::string_view proof_id="bybit.v5.user.apikey-info";
        constexpr std::string_view proof_path="/v5/user/query-api";
        constexpr std::string_view balance_id="bybit.v5.asset.balance.account-coin-balance";
        constexpr std::string_view records_id="bybit.v5.asset.transfer.unitransfer-list";
        constexpr std::string_view validate_id="bybit.v5.bot.futures-grid.validate-input";
        constexpr std::string_view detail_id="bybit.v5.bot.futures-grid.get-detail";

        std::string_view query_field(std::string_view query,std::string_view name) {
            while (!query.empty()) {
                const auto end=query.find('&');
                const auto field=query.substr(0,end);
                const auto separator=field.find('=');
                if (separator!=field.npos&&field.substr(0,separator)==name) return field.substr(separator+1);
                if (end==query.npos) break;
                query.remove_prefix(end+1);
            }
            return {};
        }

        std::string_view field(const boost::json::object& row,std::string_view key) {
            const auto* value=row.if_contains(key);
            return value&&value->is_string()?std::string_view(value->as_string()):std::string_view{};
        }

        std::int64_t timestamp(std::string_view value) {
            if (value.empty()) return 0;
            std::int64_t result{};
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),result);
            return parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size()&&result>0?result:0;
        }

        bool uuid(std::string_view value) {
            if (value.size()!=36) return false;
            for (std::size_t i=0;i<value.size();++i) {
                const char c=value[i];
                if (i==8||i==13||i==18||i==23) {
                    if (c!='-') return false;
                } else if (!((c>='0'&&c<='9')||(c>='a'&&c<='f'))) return false;
            }
            return true;
        }

        bool nonnegative_decimal(std::string_view value,bool positive=false) {
            if (value.empty()||value.front()=='.'||value.back()=='.') return false;
            bool dot=false, nonzero=false;
            std::size_t digits=0;
            for (const char c:value) {
                if (c=='.'&&!dot) dot=true;
                else if (c>='0'&&c<='9') {
                    ++digits;
                    nonzero=nonzero||c!='0';
                } else return false;
            }
            return digits<=38&&(!positive||nonzero);
        }

        auto compare_decimals(std::string_view left,std::string_view right) {
            const auto digits=[](std::string_view text) {
                const auto point=text.find('.');
                auto integer=text.substr(0,point);
                auto fraction=point==text.npos?std::string_view{}:text.substr(point+1);
                while (integer.starts_with('0')) integer.remove_prefix(1);
                while (fraction.ends_with('0')) fraction.remove_suffix(1);
                return std::pair{integer,fraction};
            };
            const auto [a,b]=digits(left);
            const auto [c,d]=digits(right);
            if (a.size()!=c.size()) return a.size()<=>c.size();
            if (a!=c) return a<=>c;
            return b<=>d;
        }

        bool scoped_transfer_read(const access::Authorization& auth,const catalog::PreparedHttp& request) {
            if (!auth.account||!auth.master||auth.account->id==auth.master->id||
                auth.account->uid==auth.master->uid||query_field(request.query,"coin")!="USDT"||
                query_field(request.query,"toMemberId")!=auth.master->uid) return false;
            if (request.identity.id==balance_id) {
                return query_field(request.query,"memberId")==auth.account->uid&&
                    query_field(request.query,"withTransferSafeAmount")=="1"&&
                    !query_field(request.query,"toAccountType").empty();
            }
            const auto start=timestamp(query_field(request.query,"startTime"));
            const auto end=timestamp(query_field(request.query,"endTime"));
            // A status filter could hide the actual result during reconciliation.
            return query_field(request.query,"fromMemberId")==auth.account->uid&&
                uuid(query_field(request.query,"transferId"))&&start>0&&end>=start&&
                end-start<=604800000&&query_field(request.query,"status").empty();
        }

        bool scoped_transfer_result(const catalog::PreparedHttp& request,const execution::Inspected& inspected) {
            if (!inspected.result.payload) return false;
            const auto parsed=qxs::parse_json(inspected.result.payload->raw);
            const auto* envelope=parsed?parsed->if_object():nullptr;
            const auto* result=envelope?envelope->if_contains("result"):nullptr;
            const auto* row=result?result->if_object():nullptr;
            if (!row) return false;
            if (request.identity.id==balance_id) {
                const auto* balance=row->if_contains("balance");
                const auto* amounts=balance?balance->if_object():nullptr;
                if (!amounts||field(*row,"memberId")!=query_field(request.query,"memberId")||
                    field(*row,"accountType")!=query_field(request.query,"accountType")||
                    field(*amounts,"coin")!="USDT"||!nonnegative_decimal(field(*amounts,"transferBalance"))||
                    !nonnegative_decimal(field(*amounts,"transferSafeAmount"))) return false;
                auto wallet=field(*amounts,"walletBalance");
                if (wallet.starts_with('-')) wallet.remove_prefix(1);
                if (!nonnegative_decimal(wallet)) return false;
                const auto ltv=field(*amounts,"ltvTransferSafeAmount");
                return ltv.empty()?query_field(request.query,"withLtvTransferSafeAmount")!="1":
                    nonnegative_decimal(ltv);
            }
            const auto* records=row->if_contains("list");
            const auto* entries=records?records->if_array():nullptr;
            // A UUID identifies at most one transfer. An empty page is still a read result.
            if (!entries||entries->size()>1) return false;
            if (entries->empty()) return true;
            const auto* entry=entries->front().if_object();
            if (!entry||field(*entry,"transferId")!=query_field(request.query,"transferId")||
                field(*entry,"fromMemberId")!=query_field(request.query,"fromMemberId")||
                field(*entry,"toMemberId")!=query_field(request.query,"toMemberId")||
                field(*entry,"coin")!="USDT"||!nonnegative_decimal(field(*entry,"amount"),true)) return false;
            const auto created=timestamp(field(*entry,"timestamp"));
            return created>0&&created/1000>=timestamp(query_field(request.query,"startTime"))/1000&&
                created/1000<=timestamp(query_field(request.query,"endTime"))/1000;
        }

        bool scoped_grid_validation(const access::Authorization& auth,const catalog::PreparedHttp& request) {
            if (!auth.account||!auth.master||auth.account->id==auth.master->id) return false;
            const auto body=qxs::parse_json(request.body);
            const auto* row=body?body->if_object():nullptr;
            if (!row||row->size()!=8) return false;
            const auto symbol=field(*row,"symbol");
            const auto lower=field(*row,"min_price"),upper=field(*row,"max_price"),leverage=field(*row,"leverage");
            return symbol.size()>4&&symbol.size()<=32&&symbol.ends_with("USDT")&&
                std::ranges::all_of(symbol,[](char c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9');})&&
                nonnegative_decimal(lower,true)&&nonnegative_decimal(upper,true)&&compare_decimals(lower,upper)<0&&
                nonnegative_decimal(leverage,true)&&compare_decimals(leverage,"1")>=0&&
                nonnegative_decimal(field(*row,"init_margin"),true);
        }

        bool documented_validation_ranges(const catalog::PreparedHttp&,const execution::Inspected& response) {
            if (!response.result.payload) return false;
            const auto parsed=qxs::parse_json(response.result.payload->raw);
            const auto* envelope=parsed?parsed->if_object():nullptr;
            const auto* result=envelope?envelope->if_contains("result"):nullptr;
            const auto* row=result?result->if_object():nullptr;
            if (!row) return false;
            for (const auto* key:{"investment","cell_number","min_price","max_price","leverage"}) {
                const auto* range=row->if_contains(key);
                const auto* bounds=range?range->if_object():nullptr;
                if (!bounds) return false;
                const auto from=field(*bounds,"from"),to=field(*bounds,"to");
                if (!nonnegative_decimal(from)||!nonnegative_decimal(to,true)||compare_decimals(from,to)>0) return false;
                if (std::string_view(key)=="cell_number"&&(from.contains('.')||to.contains('.'))) return false;
            }
            return true;
        }

        bool scoped_grid_detail(const access::Authorization& auth,const catalog::PreparedHttp& request) {
            const auto body=qxs::parse_json(request.body);
            const auto* row=body?body->if_object():nullptr;
            return auth.account&&auth.master&&auth.grant&&auth.account->id!=auth.master->id&&row&&
                auth.grant->bybit_bot_ids.contains(field(*row,"bot_id"));
        }

        bool scoped_grid_detail_result(const catalog::PreparedHttp& request,const execution::Inspected& response) {
            if (!response.result.payload) return false;
            const auto parsed=qxs::parse_json(response.result.payload->raw);
            const auto* envelope=parsed?parsed->if_object():nullptr;
            const auto* result=envelope?envelope->if_contains("result"):nullptr;
            const auto* outer=result?result->if_object():nullptr;
            const auto* item=outer?outer->if_contains("detail"):nullptr;
            const auto* detail=item?item->if_object():nullptr;
            const auto body=qxs::parse_json(request.body);
            const auto* row=body?body->if_object():nullptr;
            if (!detail||!row||field(*detail,"bot_id")!=field(*row,"bot_id")) return false;
            const auto symbol=field(*detail,"symbol");
            return symbol.size()>4&&symbol.ends_with("USDT");
        }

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
            Claims claims{"uta-read"};
            const auto* permissions=row->if_contains("permissions");
            const auto* entries=permissions?permissions->if_object():nullptr;
            const auto* wallet=entries?entries->if_contains("Wallet"):nullptr;
            const auto* grants=wallet?wallet->if_array():nullptr;
            if (!master_key&&grants&&std::ranges::any_of(*grants,[](const auto& grant) {
                return grant.is_string()&&grant.as_string()=="SubMemberTransferList";
            })) claims.emplace("uta-sub-transfer-list");
            return claims;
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
            contract.method=operation.method;
            contract.time_profile="v5";
            contract.time_operation="bybit.v5.market.time";
            contract.max_sample_age=20s;
            // Локальный допуск медленного образца /v5/market/time. Окно Bybit
            // остаётся авторитетом: timestamp вне server_time+1000 даёт 10002.
            contract.max_uncertainty=5s;
            contract.sign=sign_rest;
            contract.binding=access::AccountProofRule{std::string(proof_id),std::string(proof_path),
                operation.permission,prove_account};
            if (operation.id==balance_id||operation.id==records_id) {
                contract.authorize_request=scoped_transfer_read;
                contract.authorize_response=scoped_transfer_result;
                contract.redact_unverified_response=true;
            }
            if (operation.id==validate_id) {
                contract.authorize_request=scoped_grid_validation;
                contract.authorize_response=documented_validation_ranges;
                contract.redact_unverified_response=true;
            }
            if (operation.id==detail_id) {
                contract.authorize_request=scoped_grid_detail;
                contract.authorize_response=scoped_grid_detail_result;
                contract.redact_unverified_response=true;
            }
            contracts.emplace(operation.id,std::move(contract));
        }
    }
}
