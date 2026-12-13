#include "exchanges/bitget/private_rest.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <openssl/crypto.h>
#include <algorithm>
#include <set>
#include <string_view>
#include <vector>

namespace quaxis::gateway::bitget {
    namespace {
        using namespace std::chrono_literals;
        using access::SignedFields;
        namespace bj=boost::json;
        using Claims=std::set<std::string,std::less<>>;
        constexpr std::string_view auth="bitget-rest-v1", revision="bitget-2026-12-13-r10";
        constexpr std::string_view info_id="bitget.uta.account.info", info_path="/api/v3/account/info";
        struct Credentials {std::string_view algorithm,key,passphrase,secret;};
        std::optional<std::string_view> line(std::string_view& input) noexcept {
            const auto end=input.find('\n');
            if(end==input.npos)return {};
            const auto value=input.substr(0,end);input.remove_prefix(end+1);return value;
        }
        bool header_value(std::string_view s) noexcept {
            return !s.empty()&&s.size()<=1024&&s.front()!=' '&&s.back()!=' '&&
                std::ranges::all_of(s,[](char c){return c>=' '&&c<='~';});
        }
        std::optional<Credentials> parse(qxs::crypto::ByteView bytes) noexcept {
            if(bytes.empty()||bytes.size()>16384U)return {};
            std::string_view input(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            const auto version=line(input),alg=line(input),key=line(input),pass=line(input);
            if(!version||*version!="QXG-BITGET-REST-1"||!alg||!key||!pass||
                !header_value(*key)||!header_value(*pass)||input.empty()||input.find('\0')!=input.npos)return {};
            if(*alg=="HMAC-SHA256"){
                if(input.ends_with('\n'))input.remove_suffix(1);
                if(!header_value(input))return {};
            }else if(*alg=="RSA-SHA256"){
                // Пароль Bitget НЕ является PEM passphrase. В защищённом
                // файле поддерживается unencrypted PKCS#8/traditional RSA PEM.
                if(!input.starts_with("-----BEGIN PRIVATE KEY-----\n")&&
                   !input.starts_with("-----BEGIN RSA PRIVATE KEY-----\n"))return {};
            }else return {};
            return Credentials{*alg,*key,*pass,input};
        }
        struct WipeBytes {qxs::crypto::Bytes& v;~WipeBytes(){if(!v.empty())OPENSSL_cleanse(v.data(),v.size());}};
        // Подписываем и отправляем один и тот же encoded query, с ключами
        // в порядке ascending ASCII. Значения не декодируем и не кодируем
        // повторно. Для reviewed GET повторные ключи не документированы.
        std::optional<std::string> ordered_query(std::string_view q){
            if(q.empty())return std::string{};
            if(q.size()>2U*1024U*1024U)return {};
            std::vector<std::pair<std::string_view,std::string_view>> parts;
            while(!q.empty()){
                const auto amp=q.find('&');const auto part=q.substr(0,amp);const auto eq=part.find('=');
                if(eq==part.npos||eq==0||parts.size()>=256U)return {};
                const auto key=part.substr(0,eq);
                if(!std::ranges::all_of(key,[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';}))return {};
                if(!std::ranges::all_of(part,[](char c){return c>='!'&&c<='~'&&c!='#'&&c!='\\';}))return {};
                parts.emplace_back(key,part);
                if(amp==q.npos)break;
                q.remove_prefix(amp+1);if(q.empty())return {};
            }
            std::ranges::sort(parts,{},&std::pair<std::string_view,std::string_view>::first);
            std::string result;
            for(std::size_t i=0;i<parts.size();++i){
                if(i!=0){if(parts[i-1].first==parts[i].first)return {};result+='&';}
                result+=parts[i].second;
            }
            return result;
        }
        std::expected<Claims,Status> proof_claims(const access::Account& account,const access::Account& master,
                const execution::HttpResult& result){
            if(result.status!=Status::ok||!result.payload||!result.payload->json_valid||result.payload->raw.size()>65536U)
                return std::unexpected(Status::auth_failed);
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=12;limits.max_nodes=4096;
            const auto doc=qxs::parse_json(result.payload->raw,limits);
            if(!doc||!doc->is_object())return std::unexpected(Status::auth_failed);
            const auto* data=doc->as_object().if_contains("data");if(!data||!data->is_object())return std::unexpected(Status::auth_failed);
            const auto& d=data->as_object();
            const auto* uid=d.if_contains("userId"),*parent=d.if_contains("parentId"),*type=d.if_contains("permType"),*perms=d.if_contains("permissions");
            if(!uid||!uid->is_string()||!parent||!parent->is_string()||!type||!type->is_string()||!perms||!perms->is_array()||perms->as_array().size()>128U)
                return std::unexpected(Status::auth_failed);
            const auto view=[](const bj::value& v){return std::string_view(v.as_string().data(),v.as_string().size());};
            if(view(*uid)!=account.uid||master.id!=account.master||
                (account.id==master.id?!view(*parent).empty():view(*parent)!=master.uid))return std::unexpected(Status::access_denied);
            if(view(*type)!="read-only"&&view(*type)!="read-and-write")return std::unexpected(Status::auth_failed);
            Claims claims{"signed-key"};
            for(const auto& item:perms->as_array()){
                if(!item.is_string()||item.as_string().size()>128U)return std::unexpected(Status::auth_failed);
                const auto permission=view(item);
                if(permission=="uta_mgt"){
                    claims.emplace(permission);
                    // Только подтверждённая принадлежность ключа master.
                    if(account.id==master.id)claims.emplace("uta_mgt_master");
                }else if(permission=="uta_trade"){
                    claims.emplace(permission);
                    if(account.id==master.id)claims.emplace("uta_trade_master");
                    // Некоторые GET (ADL и история позиций) требуют RW key
                    // у Bitget, но остаются локальными read-only grants.
                    if(view(*type)=="read-and-write")claims.emplace("uta_trade_write");
                }
            }
            return claims;
        }
        struct Reviewed {const char* id;const char* path;const char* permission;};
        constexpr Reviewed reads[]{
            {"bitget.uta.account.info","/api/v3/account/info","signed-key"},
            {"bitget.uta.account.settings","/api/v3/account/settings","uta_mgt"},
            {"bitget.uta.account.deduct-info","/api/v3/account/deduct-info","uta_mgt"},
            {"bitget.uta.account.delta-info","/api/v3/account/delta-info","uta_mgt"},
            {"bitget.uta.account.assets","/api/v3/account/assets","uta_mgt"},
            {"bitget.uta.account.fee-rate","/api/v3/account/fee-rate","uta_mgt"},
            {"bitget.uta.account.funding-assets","/api/v3/account/funding-assets","uta_mgt"},
            {"bitget.uta.account.collateral-type","/api/v3/account/collateral-type","uta_mgt"},
            {"bitget.uta.account.max-transferable","/api/v3/account/max-transferable","uta_mgt"},
            {"bitget.uta.account.max-withdrawal","/api/v3/account/max-withdrawal","uta_mgt"},
            {"bitget.uta.account.convert-records","/api/v3/account/convert-records","uta_mgt"},
            {"bitget.uta.account.max-borrowable","/api/v3/account/max-borrowable","uta_mgt"},
            {"bitget.uta.account.payment-coins","/api/v3/account/payment-coins","uta_mgt"},
            {"bitget.uta.account.repayable-coins","/api/v3/account/repayable-coins","uta_mgt"},
            {"bitget.uta.account.all-fee-rate","/api/v3/account/all-fee-rate","uta_mgt"},
            {"bitget.uta.account.eligible-discount-rate","/api/v3/account/eligible-discount-rate","uta_mgt"},
            {"bitget.uta.account.eligible-loan-info","/api/v3/account/eligible-loan-info","uta_mgt"},
            {"bitget.uta.account.eligible-margin-tier","/api/v3/account/eligible-margin-tier","uta_mgt"},
            {"bitget.uta.account.eligible-symbols","/api/v3/account/eligible-symbols","uta_mgt"},
            {"bitget.uta.account.small-assets","/api/v3/convert/small-assets","uta_mgt"},
            {"bitget.uta.trade.order-info","/api/v3/trade/order-info","uta_trade"},
            {"bitget.uta.trade.fills","/api/v3/trade/fills","uta_trade"},
            {"bitget.uta.trade.history-orders","/api/v3/trade/history-orders","uta_trade"},
            {"bitget.uta.trade.loan-data","/api/v3/trade/loan-data","uta_trade"},
            {"bitget.uta.market.interest-rate-history","/api/v3/market/interest-rate-history","uta_mgt"},
            {"bitget.uta.account.financial-records","/api/v3/account/financial-records","uta_mgt"},
            {"bitget.uta.account.funding-financial-records","/api/v3/account/funding-financial-records","uta_mgt"},
            {"bitget.uta.account.deposit-records","/api/v3/account/deposit-records","uta_mgt"},
            {"bitget.uta.account.withdrawal-records","/api/v3/account/withdrawal-records","uta_mgt"},
            {"bitget.uta.user.sub-list","/api/v3/user/sub-list","uta_mgt_master"},
            {"bitget.uta.trade.unfilled-orders","/api/v3/trade/unfilled-orders","uta_trade"},
            {"bitget.uta.position.current-position","/api/v3/position/current-position","uta_trade"},
            {"bitget.uta.position.history-position","/api/v3/position/history-position","uta_trade_write"},
            {"bitget.uta.position.adl-rank","/api/v3/position/adlRank","uta_trade_write"},
            {"bitget.uta.copy.copy-max-transferable","/api/v3/copy/futures/copy-max-transferable","uta_mgt"},
            {"bitget.uta.copy.copy-profit-details","/api/v3/copy/futures/copy-profit-details","uta_trade"},
            {"bitget.uta.copy.copy-settings","/api/v3/copy/futures/copy-settings","uta_trade"},
            {"bitget.uta.copy.copy-transfer-record","/api/v3/copy/futures/copy-transfer-record","uta_mgt"},
            {"bitget.uta.copy.current-copy","/api/v3/copy/futures/current-copy","uta_trade"},
            {"bitget.uta.copy.current-positions","/api/v3/copy/futures/current-positions","uta_trade"},
            {"bitget.uta.copy.current-tpsl-orders","/api/v3/copy/futures/current-tpsl-orders","uta_trade"},
            {"bitget.uta.copy.tpsl-order-history","/api/v3/copy/futures/tpsl-order-history","uta_trade"},
            {"bitget.uta.account.pre-set-leverage","/api/v3/account/pre-set-leverage","uta_mgt"},
            {"bitget.uta.account.sub-transfer-record","/api/v3/account/sub-transfer-record","uta_mgt_master"},
            {"bitget.uta.account.sub-deposit-records","/api/v3/account/sub-deposit-records","uta_mgt_master"},
            {"bitget.uta.account.transferable-coins","/api/v3/account/transferable-coins","uta_mgt"},
            {"bitget.uta.user.sub-api-list","/api/v3/user/sub-api-list","uta_mgt_master"},
            {"bitget.uta.account.sub-unified-assets","/api/v3/account/sub-unified-assets","uta_mgt_master"},
            {"bitget.uta.convert.small-assets-history","/api/v3/convert/small-assets-history","uta_mgt"},
            {"bitget.uta.user.rate-limit-quota","/api/v3/user/rate-limit-quota","uta_mgt"},
            {"bitget.uta.trade.grid.bot-detail","/api/v3/trade/grid/bot-detail","uta_trade"},
            {"bitget.uta.trade.grid.list-details","/api/v3/trade/grid/list-details","uta_trade"},
            {"bitget.uta.trade.grid.neutral-bot-detail","/api/v3/trade/grid/neutral-bot-detail","uta_trade"},
            {"bitget.uta.trade.grid.neutral-list-details","/api/v3/trade/grid/neutral-list-details","uta_trade"},
            {"bitget.uta.trade.history-strategy-orders","/api/v3/trade/history-strategy-orders","uta_trade"},
            {"bitget.uta.trade.strategy-sub-orders","/api/v3/trade/strategy-sub-orders","uta_trade"},
            {"bitget.uta.trade.unfilled-strategy-orders","/api/v3/trade/unfilled-strategy-orders","uta_trade"},
            {"bitget.uta.account.move-position-history","/api/v3/account/move-position-history","uta_trade_master"},
            {"bitget.uta.loan.borrow-history","/api/v3/loan/borrow-history","uta_mgt"},
            {"bitget.uta.loan.borrow-ongoing","/api/v3/loan/borrow-ongoing","uta_mgt"},
            {"bitget.uta.loan.coins","/api/v3/loan/coins","uta_mgt"},
            {"bitget.uta.loan.debts","/api/v3/loan/debts","uta_mgt"},
            {"bitget.uta.loan.interest","/api/v3/loan/interest","uta_mgt"},
            {"bitget.uta.loan.reduces","/api/v3/loan/reduces","uta_mgt"},
            {"bitget.uta.loan.pledge-rate-history","/api/v3/loan/pledge-rate-history","uta_mgt"},
            {"bitget.uta.loan.repay-history","/api/v3/loan/repay-history","uta_mgt"},
            {"bitget.uta.earn.cashplus.history-orders","/api/v3/earn/cashplus/history-orders","uta_mgt"},
            {"bitget.uta.earn.cashplus.positions","/api/v3/earn/cashplus/positions","uta_mgt"},
            {"bitget.uta.earn.cashplus.redeem-info","/api/v3/earn/cashplus/redeem-info","uta_mgt"},
            {"bitget.uta.earn.cashplus.redeem-result","/api/v3/earn/cashplus/redeem-result","uta_mgt"},
            {"bitget.uta.earn.cashplus.subscribe-info","/api/v3/earn/cashplus/subscribe-info","uta_mgt"},
            {"bitget.uta.earn.cashplus.subscribe-result","/api/v3/earn/cashplus/subscribe-result","uta_mgt"},
            {"bitget.uta.earn.elite-assets","/api/v3/earn/elite-assets","uta_mgt"},
            {"bitget.uta.earn.elite-product","/api/v3/earn/elite-product","uta_mgt"},
            {"bitget.uta.earn.elite-records","/api/v3/earn/elite-records","uta_mgt"},
            {"bitget.uta.earn.elite-subscribe-info","/api/v3/earn/elite-subscribe-info","uta_mgt"},
            {"bitget.uta.earn.elite-subscribe-result","/api/v3/earn/elite-subscribe-result","uta_mgt"},
            {"bitget.uta.earn.elite-redeem-info","/api/v3/earn/elite-redeem-info","uta_mgt"},
            {"bitget.uta.ins-loan.loan-order","/api/v3/ins-loan/loan-order","uta_mgt"},
            {"bitget.uta.ins-loan.ensure-coins-convert","/api/v3/ins-loan/ensure-coins-convert","uta_mgt"},
            {"bitget.uta.ins-loan.product-infos","/api/v3/ins-loan/product-infos","uta_mgt"},
            {"bitget.uta.ins-loan.repaid-history","/api/v3/ins-loan/repaid-history","uta_mgt"},
            {"bitget.uta.ins-loan.risk-unit","/api/v3/ins-loan/risk-unit","uta_mgt_master"},
            {"bitget.uta.ins-loan.symbols","/api/v3/ins-loan/symbols","uta_mgt"},
            {"bitget.uta.custody.assets","/api/v3/custody/assets","uta_mgt"},
            {"bitget.uta.custody.binding-info","/api/v3/custody/binding-info","uta_mgt"},
            {"bitget.uta.custody.delegated-records","/api/v3/custody/delegated-records","uta_mgt"},
            {"bitget.uta.custody.settlement-records","/api/v3/custody/settlement-records","uta_mgt"},
            {"bitget.uta.account.reality-fills","/api/v3/account/reality-fills","uta_trade"},
            {"bitget.uta.account.reality-orderbook","/api/v3/account/reality-orderbook","uta_trade"},
            {"bitget.uta.account.reality-orderbook-segmented","/api/v3/account/reality-orderbook-segmented","uta_trade"},
            {"bitget.uta.account.stp-groups","/api/v3/account/stp-groups","uta_mgt_master"},
            {"bitget.uta.cfd.account.instruments","/api/v3/cfd/account/instruments","uta_trade"},
            {"bitget.uta.cfd.market.history-candlestick","/api/v3/cfd/market/history-candlestick","uta_trade"},
            {"bitget.uta.cfd.market.tickers","/api/v3/cfd/market/tickers","uta_trade"},
            {"bitget.uta.cfd.trade.current-positions","/api/v3/cfd/trade/current-positions","uta_trade_master"},
            {"bitget.uta.cfd.trade.history-order","/api/v3/cfd/trade/history-order","uta_trade_master"},
            {"bitget.uta.cfd.trade.unfilled-order","/api/v3/cfd/trade/unfilled-order","uta_trade_master"},
        };
    }
    std::expected<SignedFields,Status> sign_rest_read(const catalog::PreparedHttp& p,qxs::crypto::ByteView material,access::SigningTime time){
        try{
            if(p.identity.exchange!="bitget"||p.identity.profile!="uta-v3"||p.identity.environment!=Environment::live||
                p.identity.access!=Access::private_account||p.identity.effect!=Effect::read||p.method!=catalog::Method::get||
                p.origin!="https://api.bitget.com"||!p.path.starts_with("/api/v3/")||!p.body.empty()||!p.content_type.empty()||!p.headers.empty()||
                time.timestamp_ms<946684800000LL||time.timestamp_ms>4102444800000LL||time.uncertainty<0ms||time.uncertainty>2s)
                return std::unexpected(Status::config_error);
            const auto key=parse(material);if(!key)return std::unexpected(Status::auth_failed);
            auto query=ordered_query(p.query);if(!query)return std::unexpected(Status::invalid_request);
            const auto ts=std::to_string(time.timestamp_ms);
            const auto preimage=ts+"GET"+p.path+(query->empty()?std::string{}:"?"+*query);
            qxs::Result<qxs::crypto::Bytes> signature=std::unexpected(std::make_error_code(std::errc::invalid_argument));
            if(key->algorithm=="HMAC-SHA256")signature=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes(key->secret),qxs::encoding::bytes(preimage));
            else {
                auto rsa=qxs::crypto::Key::private_pem(key->secret);
                if(!rsa||rsa->kind()!=qxs::crypto::KeyKind::rsa||!rsa->has_private())return std::unexpected(Status::auth_failed);
                signature=rsa->sign(qxs::crypto::Signature::rsa_pkcs1_sha256,qxs::encoding::bytes(preimage));
            }
            if(!signature)return std::unexpected(Status::auth_failed);
            WipeBytes wipe{*signature};auto encoded=qxs::encoding::base64_encode(*signature);
            if(!encoded)return std::unexpected(Status::auth_failed);
            SignedFields out{std::move(*query),{}, {}};
            // Существующий PrivateExecutor очищает signed fields после
            // admission. Не логируем credential или signature ни в одном пути.
            out.headers.reserve(4);
            out.headers.emplace_back("ACCESS-KEY",std::string(key->key));
            out.headers.emplace_back("ACCESS-PASSPHRASE",std::string(key->passphrase));
            out.headers.emplace_back("ACCESS-TIMESTAMP",ts);
            out.headers.emplace_back("ACCESS-SIGN",std::move(*encoded));
            return out;
        }catch(const std::bad_alloc&){return std::unexpected(Status::overloaded);}
        catch(...){return std::unexpected(Status::auth_failed);}
    }
    std::shared_ptr<const access::PrivateContracts> private_read_contracts(){
        auto out=std::make_shared<access::PrivateContracts>();
        for(const auto& row:reads){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            c.method=catalog::Method::get;c.effect=Effect::read;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest_read;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            out->emplace(c.operation,std::move(c));
        }
        return out;
    }
}
