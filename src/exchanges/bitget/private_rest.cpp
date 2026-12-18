#include "exchanges/bitget/reviewed_rest.hpp"
#include "exchanges/bitget/private_rest.hpp"
#include "access/digest.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <openssl/crypto.h>
#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <vector>

namespace quaxis::gateway::bitget {
    namespace {
        using namespace std::chrono_literals;
        using access::SignedFields;
        using access::CommandScope;
        namespace bj=boost::json;
        using Claims=std::set<std::string,std::less<>>;
        constexpr std::string_view auth="bitget-rest-v1", revision=reviewed::revision;
        constexpr const char* previous_revisions[]{"bitget-2026-12-15-r24","bitget-2026-12-17-r25"};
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
        std::optional<Credentials> parse(qxs::crypto::ByteView bytes,bool demo=false) noexcept {
            if(bytes.empty()||bytes.size()>16384U)return {};
            std::string_view input(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            const auto version=line(input),alg=line(input),key=line(input),pass=line(input);
            if(!version||*version!=(demo?"QXG-BITGET-DEMO-REST-1":"QXG-BITGET-REST-1")||!alg||!key||!pass||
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
        // повторно. Повтор status разрешён только двум Stock+ order endpoints.
        std::optional<std::string> ordered_query(std::string_view q,bool repeat_status){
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
            std::stable_sort(parts.begin(),parts.end(),[](const auto& a,const auto& b){return a.first<b.first;});
            std::string result;
            for(std::size_t i=0;i<parts.size();++i){
                if(i!=0){if(parts[i-1].first==parts[i].first&&!(repeat_status&&parts[i].first=="status"))return {};result+='&';}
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
            if(!uid||!uid->is_string()||!parent||(!parent->is_string()&&!parent->is_null())||
                !type||!type->is_string()||!perms||!perms->is_array()||perms->as_array().size()>128U)
                return std::unexpected(Status::auth_failed);
            const auto view=[](const bj::value& v){return std::string_view(v.as_string().data(),v.as_string().size());};
            const auto parent_uid=parent->is_null()?std::string_view{}:view(*parent);
            if(view(*uid)!=account.uid||master.id!=account.master||
                (account.id==master.id?!parent_uid.empty():parent_uid!=master.uid))return std::unexpected(Status::access_denied);
            const auto permission_type=view(*type);
            // account.info возвращает read_and_write в live UTA;
            // официальный пример использует форму с дефисами.
            const bool can_write=permission_type=="read-and-write"||permission_type=="read_and_write";
            if(!can_write&&permission_type!="read-only"&&permission_type!="read_only")
                return std::unexpected(Status::auth_failed);
            Claims claims{"signed-key"};
            if(can_write)claims.emplace("signed-key-write");
            // Локальное подтверждение master identity, НЕ provider entitlement.
            if(account.id==master.id)claims.emplace("signed-key-master");
            for(const auto& item:perms->as_array()){
                if(!item.is_string()||item.as_string().size()>128U)return std::unexpected(Status::auth_failed);
                const auto permission=view(item);
                if(permission=="uta_mgt"){
                    claims.emplace(permission);
                    if(can_write){
                        claims.emplace("uta_mgt_write");
                        if(account.id==master.id)claims.emplace("uta_mgt_master_write");
                    }
                    // Только подтверждённая принадлежность ключа master.
                    if(account.id==master.id)claims.emplace("uta_mgt_master");
                }else if(permission=="copy_futures_order"||permission=="copy_futures_position"){
                    claims.emplace(permission);
                    if(permission=="copy_futures_order"&&can_write)claims.emplace("copy_futures_order_write");
                }else if(permission=="withdraw"){
                    if(can_write){
                        claims.emplace("withdraw_write");if(account.id==master.id)claims.emplace("withdraw_master_write");
                    }
                }else if(permission=="uta_trade"){
                    claims.emplace(permission);
                    if(account.id==master.id)claims.emplace("uta_trade_master");
                    // Некоторые GET (ADL и история позиций) требуют RW key
                    // у Bitget, но остаются локальными read-only grants.
                    if(can_write){
                        claims.emplace("uta_trade_write");
                        if(account.id==master.id)claims.emplace("uta_trade_master_write");
                    }
                }
            }
            if(claims.contains("uta_mgt_write")&&claims.contains("uta_trade_write"))claims.emplace("uta_mgt_trade_write");
            return claims;
        }
        // Восстановление только по durable reference. В нём нет payload,
        // секретов или подписи. Hex нужен для допустимых в Bitget ':' и '/'.
        constexpr std::string_view hex_digits="0123456789abcdef";
        bool oid_valid(std::string_view id) noexcept {
            return !id.empty()&&id.size()<=32U&&std::ranges::all_of(id,[](char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c==':'||c=='/'||c=='_'||c=='-';});
        }
        bool order_id_valid(std::string_view id) noexcept {
            return !id.empty()&&id.size()<=64U&&std::ranges::all_of(id,[](char c){return c>='0'&&c<='9';});
        }
        bool category_valid(std::string_view category) noexcept {
            return category=="SPOT"||category=="MARGIN"||category=="USDT-FUTURES"||category=="USDC-FUTURES"||category=="COIN-FUTURES";
        }
        std::string_view field(const bj::object& object,std::string_view name) noexcept {
            const auto* v=object.if_contains(name);if(!v||!v->is_string())return {};
            return {v->as_string().data(),v->as_string().size()};
        }
        std::string hex_id(std::string_view id){
            std::string out;out.reserve(id.size()*2U);
            for(char ch:id){const auto byte=static_cast<unsigned char>(ch);out+=hex_digits[byte>>4U];out+=hex_digits[byte&15U];}
            return out;
        }
        std::optional<std::string> unhex_id(std::string_view id){
            if(id.empty()||id.size()>64U||id.size()%2U!=0U)return {};
            std::string out;out.reserve(id.size()/2U);
            for(std::size_t n=0;n<id.size();n+=2U){const auto hi=hex_digits.find(id[n]),lo=hex_digits.find(id[n+1U]);
                if(hi==hex_digits.npos||lo==hex_digits.npos)return {};
                out+=static_cast<char>((hi<<4U)|lo);
            }
            if(!oid_valid(out))return {};
            return out;
        }
        struct OrderReference {char kind;std::string category,id;};
        std::optional<OrderReference> parse_order_ref(std::string_view ref){
            if(ref.size()<4U||ref[1]!='.')return {};
            const auto kind=ref.front();ref.remove_prefix(2);const auto dot=ref.find('.');
            if(dot==ref.npos||!category_valid(ref.substr(0,dot)))return {};
            std::string category(ref.substr(0,dot));ref.remove_prefix(dot+1U);
            if(kind=='p'){
                if(ref.size()!=32U||!std::ranges::all_of(ref,[](char c){return hex_digits.find(c)!=hex_digits.npos;}))return {};
                return OrderReference{kind,std::move(category),std::string(ref)};
            }
            if(kind=='o'&&order_id_valid(ref))return OrderReference{kind,std::move(category),std::string(ref)};
            if(kind=='c'){auto oid=unhex_id(ref);if(oid)return OrderReference{kind,std::move(category),std::move(*oid)};}
            return {};
        }
        void append_scope(std::string& out,std::string_view field_value){out+=std::to_string(field_value.size());out+=':';out+=field_value;}
        std::expected<std::string,Status> bind_order(catalog::PreparedHttp& p,const access::CommandScope& scope,std::string_view uid){
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=8;limits.max_nodes=256U;
            auto doc=qxs::parse_json(p.body,limits);
            if(!doc||!doc->is_object())return std::unexpected(Status::invalid_request);
            auto& data=doc->as_object();const auto category=field(data,"category");
            if(!category_valid(category)||!valid_identifier(scope.command_id)||!valid_identifier(uid))return std::unexpected(Status::invalid_request);
            if(p.path=="/api/v3/trade/place-order"){
                // Stable namespace: UID, account and principal, not the key
                // generation or catalog revision. Same command cannot turn
                // into a new upstream identifier after key rotation/reload.
                std::string ns="QXG-BITGET-PLACE-1";
                for(const std::string_view value:{std::string_view(scope.principal),std::string_view(scope.exchange),std::string_view(scope.profile),std::string_view(scope.account),std::string_view(scope.environment),uid,std::string_view(scope.command_id)})append_scope(ns,value);
                auto digest=access::digest(ns);if(!digest||digest->size()!=64U)return std::unexpected(Status::internal_error);
                const auto oid=digest->substr(0,32);
                if(data.if_contains("clientOid")&&field(data,"clientOid")!=oid)return std::unexpected(Status::invalid_request);
                // Копируем category до insert, который может инвалидировать
                // string_view. Payload целиком участвует в journal fingerprint.
                auto reference="p."+std::string(category)+"."+oid;
                // stable_erase сохраняет порядок остальных полей,
                // заданный компилятором HTTP-контракта. Обычный erase
                // переносит последний элемент на место удалённого и меняет
                // fingerprint при повторе с явно указанным clientOid.
                data.stable_erase("clientOid");
                data["clientOid"]=oid;
                p.body=bj::serialize(data);return reference;
            }
            if(p.path!="/api/v3/trade/cancel-order")return std::unexpected(Status::unsupported_operation);
            const auto order=field(data,"orderId"),client=field(data,"clientOid");
            if(!order.empty()&&!client.empty())return std::unexpected(Status::invalid_request);
            if(order_id_valid(order))return "o."+std::string(category)+"."+std::string(order);
            if(oid_valid(client))return "c."+std::string(category)+"."+hex_id(client);
            return std::unexpected(Status::invalid_request);
        }
        // Рекурсивный порядок ключей объекта для fingerprint и wire.
        // Массивы не сортируем: порядок может быть частью контракта биржи.
        bj::value canonical_json(const bj::value& value){
            if(const auto* o=value.if_object()){
                std::map<std::string,bj::value,std::less<>> sorted;
                for(const auto& item:*o)sorted.emplace(std::string(item.key()),canonical_json(item.value()));
                bj::object out;for(auto& [key,v]:sorted)out.emplace(key,std::move(v));return out;
            }
            if(const auto* a=value.if_array()){
                bj::array out;out.reserve(a->size());for(const auto& v:*a)out.push_back(canonical_json(v));return out;
            }
            return value;
        }
        // A UID is a decimal string validated before URI encoding, so its
        // encoded representation is identical. No decoding of arbitrary user
        // values is needed to compare this scope.
        std::string_view query_uid(std::string_view query){
            while(!query.empty()){
                const auto amp=query.find('&');const auto part=query.substr(0,amp);
                if(part.starts_with("subUid="))return part.substr(7U);
                if(amp==query.npos)break;
                query.remove_prefix(amp+1U);
            }
            return {};
        }
        bool scoped_withdrawal(const access::Authorization& authz,const catalog::PreparedHttp& p){
            if(!authz.account||!authz.grant)return false;
            const bool broker=p.path=="/api/v3/broker/sub-withdrawal";
            if(!broker&&p.path!="/api/v3/account/withdrawal")return false;
            if(broker&&authz.account->id!=authz.account->master)return false;
            auto doc=qxs::parse_json(p.body);if(!doc||!doc->is_object())return false;
            const auto& o=doc->as_object();const auto method=field(o,broker?"dest":"transferType");
            auto inner=field(o,"innerToType");if(method=="internal_transfer"&&inner.empty())inner="uid";
            const access::WithdrawalDestination target{std::string(field(o,"subUid")),std::string(field(o,"coin")),std::string(method),std::string(field(o,"chain")),std::string(field(o,"address")),std::string(field(o,"tag")),std::string(inner),std::string(field(o,"areaCode"))};
            return authz.grant->withdrawal_destinations.contains(target);
        }
        bool scoped_admin(const access::Authorization& authz,const catalog::PreparedHttp& p){
            if(!authz.account||!authz.grant)return false;
            if(p.path=="/api/v3/account/sub-deposit-address")return authz.account->id==authz.account->master&&
                authz.grant->target_uids.contains(query_uid(p.query));
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=12;limits.max_nodes=4096U;
            auto doc=qxs::parse_json(p.body,limits);if(!doc||!doc->is_object())return false;
            const auto& params=doc->as_object();const auto& owner=*authz.account;
            const bool master=owner.id==owner.master;
            const auto child=[&](std::string_view uid){return master&&uid!=owner.uid&&authz.grant->target_uids.contains(uid);};
            const auto self_or_child=[&](std::string_view uid){return uid==owner.uid||child(uid);};
            if(p.path=="/api/v3/account/adjust-account-mode")return !params.if_contains("targetUid")||self_or_child(field(params,"targetUid"));
            if(p.path=="/api/v3/user/delete-sub"||p.path=="/api/v3/user/freeze-sub"||
                p.path=="/api/v3/broker/modify-sub"||p.path=="/api/v3/broker/modify-subaccount-email"||p.path=="/api/v3/broker/sub-deposit-address")return child(field(params,"subUid"));
            // Pair validation in Policy::load pins both UIDs to one master,
            // exact exchange/profile/environment, and caller direction.
            if(p.path=="/api/v3/account/move-positions")return master&&authz.grant->transfer_pairs.contains({std::string(field(params,"fromUid")),std::string(field(params,"toUid"))});
            if(p.path=="/api/v3/account/sub-master-transfer")return !master&&std::ranges::any_of(authz.grant->transfer_pairs,[&](const auto& pair){return pair.first==owner.uid;});
            if(p.path=="/api/v3/ins-loan/bind-uid"){
                auto risk=field(params,"riskUnitId");
                if(master&&risk.empty())return false;
                if(!master){if(!risk.empty()&&risk!=owner.uid)return false;risk=owner.uid;}
                return authz.grant->transfer_pairs.contains({std::string(risk),std::string(field(params,"uid"))});
            }
            if(p.path=="/api/v3/account/add-groups-members"||p.path=="/api/v3/account/remove-groups-members"){
                auto uids=field(params,"uids");std::size_t count=0;
                for(;;){const auto comma=uids.find(',');const auto uid=uids.substr(0,comma);
                    if(++count>50U||!child(uid))return false;
                    if(comma==uids.npos)return true;
                    uids.remove_prefix(comma+1U);
                }
            }
            if(p.path=="/api/v3/user/set-rate-limit-quota"){
                const auto* uids=params.if_contains("uids");if(!uids)return !master;
                const auto* a=uids->if_array();if(!a||a->empty()||a->size()>50U)return false;
                if(!master&&a->size()!=1U)return false;
                for(const auto& v:*a){if(!v.is_string())return false;const auto& s=v.as_string();const std::string_view uid{s.data(),s.size()};
                    if(master?!child(uid):uid!=owner.uid)return false;}
                return true;
            }
            return false;
        }
        // Only these explicitly reviewed IPC decimal-string fields become
        // JSON numbers on the wire. Never parse through double or inject raw
        // caller-controlled JSON. Validate again at the serialization boundary.
        bool wire_decimal(std::string_view value) noexcept {
            if(value.empty()||value.size()>64U||value.front()=='.'||value.back()=='.'||
                (value.size()>1U&&value.front()=='0'&&value[1]!='.'))return false;
            bool point=false,nonzero=false;
            for(const char c:value){if(c=='.'&&!point){point=true;continue;}if(c<'0'||c>'9')return false;nonzero=nonzero||c!='0';}
            return nonzero;
        }
        std::optional<std::string> exact_numeric_wire(const bj::value& value,bool cash,bool twap,bool nested=false){
            if(const auto* o=value.if_object()){
                std::string out="{";bool first=true;
                for(const auto& item:*o){
                    if(!first)out+=',';
                    first=false;out+=bj::serialize(bj::value(item.key()));out+=':';
                    const auto k=item.key();const bool numeric=(cash&&!nested&&k=="amount")||(twap&&nested&&
                        (k=="limitOffsetPercentage"||k=="limitOffsetSpread"||k=="twapTerminationPrice"||k=="twapTriggerPrice"));
                    if(numeric){const auto text=field(*o,k);if(!wire_decimal(text))return {};out+=text;}
                    else if(twap&&!nested&&k=="twapParams"){
                        auto inner=exact_numeric_wire(item.value(),false,true,true);if(!inner)return {};out+=*inner;
                    }else out+=bj::serialize(item.value());
                }
                out+='}';return out;
            }
            if(const auto* array=value.if_array()){
                std::string out="[";bool first=true;for(const auto& v:*array){if(!first)out+=',';first=false;
                    auto inner=exact_numeric_wire(v,cash,twap,nested);if(!inner)return {};out+=*inner;}
                out+=']';return out;
            }
            return {};
        }
        // Область доступа credential API определяется оператором, а не
        // клиентским произвольным UID/API key. Query раскрывает секреты, поэтому
        // также требует credential grant и одноразовый durable command ID.
        bool scoped_credential(const access::Authorization& authz,const catalog::PreparedHttp& p){
            if(!authz.account||!authz.grant||authz.account->id!=authz.account->master)return false;
            if(p.method==catalog::Method::get)return p.path=="/api/v3/broker/query-sub-apikey"&&
                authz.grant->target_uids.contains(query_uid(p.query));
            auto doc=qxs::parse_json(p.body);if(!doc||!doc->is_object())return false;
            const auto& o=doc->as_object();
            if(p.path=="/api/v3/user/sub-account/agent-create")return true;
            if(o.if_contains("subUid")&&!authz.grant->target_uids.contains(field(o,"subUid")))return false;
            if(o.if_contains("apiKey")){
                auto hash=access::digest(field(o,"apiKey"));
                if(!hash||!authz.grant->target_key_hashes.contains(*hash))return false;
            }
            return o.if_contains("subUid")||o.if_contains("apiKey");
        }
        bool credential_response(const catalog::PreparedHttp& p,const execution::Inspected& response){
            // Не отдаём чужие ключи даже при формально успешном ответе.
            if(!response.result.payload||!response.result.payload->json_valid)return false;
            const auto v=qxs::parse_json(response.result.payload->raw);if(!v||!v->is_object())return false;
            const auto* data=v->as_object().if_contains("data");
            if(!data||!data->is_object())return p.path=="/api/v3/broker/delete-sub-apikey";
            const auto& d=data->as_object();
            if(p.method==catalog::Method::get)return field(d,"subUid")==query_uid(p.query);
            auto request=qxs::parse_json(p.body);if(!request||!request->is_object())return false;
            const auto& args=request->as_object();
            if(d.if_contains("subUid")&&args.if_contains("subUid")&&field(d,"subUid")!=field(args,"subUid"))return false;
            // Для modify провайдер может вернуть маску ключа, но не чужой ключ.
            if(args.if_contains("apiKey")&&d.if_contains("apiKey")){
                auto echo=field(d,"apiKey");if(echo.empty()||(echo!=field(args,"apiKey")&&!std::ranges::all_of(echo,[](char x){return x=='*';})))return false;
            }
            return true;
        }
        std::expected<std::string,Status> bind_credential(catalog::PreparedHttp& p,const CommandScope&,std::string_view){
            if(p.method==catalog::Method::get){auto query=ordered_query(p.query,false);if(!query)return std::unexpected(Status::invalid_request);p.query=std::move(*query);}
            // Никакой recovery reference из секретных полей. Generic executor
            // использует keyed fingerprint фактически отправляемых байтов.
            return std::string("credential-v1");
        }
        std::expected<std::string,Status> bind_query_command(catalog::PreparedHttp& p,const CommandScope&,std::string_view){
            if(p.method!=catalog::Method::post||!p.body.empty()||p.query.empty())return std::unexpected(Status::invalid_request);
            auto query=ordered_query(p.query,false);if(!query)return std::unexpected(Status::invalid_request);p.query=std::move(*query);
            auto hash=access::digest(p.query);if(!hash)return std::unexpected(hash.error());return "external."+*hash;
        }
        std::expected<std::string,Status> bind_external(catalog::PreparedHttp& p,const CommandScope& scope,std::string_view uid){
            if(p.method==catalog::Method::get){
                if((p.path!="/api/v3/account/deposit-address"&&p.path!="/api/v3/account/sub-deposit-address")||!p.body.empty()||p.query.empty())return std::unexpected(Status::invalid_request);
                auto query=ordered_query(p.query,false);if(!query)return std::unexpected(Status::invalid_request);p.query=std::move(*query);
                auto hash=access::digest(p.query);if(!hash)return std::unexpected(hash.error());return "external."+*hash;
            }
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=12;limits.max_nodes=4096U;
            auto doc=qxs::parse_json(p.body,limits);
            if(!doc||!valid_identifier(uid)||!valid_identifier(scope.command_id))return std::unexpected(Status::invalid_request);
            if(p.path=="/api/v3/trade/batch-modify-order"){
                if(!doc->is_array())return std::unexpected(Status::invalid_request);
                p.body=bj::serialize(canonical_json(*doc));auto hash=access::digest(p.body);
                if(!hash)return std::unexpected(hash.error());
                return "external."+*hash;
            }
            if(!doc->is_object())return std::unexpected(Status::invalid_request);
            auto& data=doc->as_object();
            std::string reference;
            if(p.path=="/api/v3/account/borrow"){
                // Bitget documents a custom borrow ID, but no correlated
                // lookup of this UTA borrowing command. Bind ID to the scope
                // for external reconciliation, not as a promise of idempotency.
                std::string seed="QXG-BITGET-BORROW-1";
                for(const std::string_view v:{std::string_view(scope.principal),std::string_view(scope.exchange),std::string_view(scope.profile),std::string_view(scope.account),std::string_view(scope.environment),uid,std::string_view(scope.command_id)})append_scope(seed,v);
                auto hash=access::digest(seed);if(!hash)return std::unexpected(hash.error());
                const auto oid=hash->substr(0,32);
                if(data.if_contains("clientOid")&&field(data,"clientOid")!=oid)return std::unexpected(Status::invalid_request);
                data["clientOid"]=oid;reference="borrow."+oid;
            }else if(p.path=="/api/v3/account/sub-master-transfer"||p.path=="/api/v3/earn/cashplus/subscribe"||
                p.path=="/api/v3/trade/place-strategy-order"||p.path=="/api/v3/trade/place-reality-order"||
                p.path=="/api/v3/account/withdrawal"||p.path=="/api/v3/broker/sub-withdrawal"){
                std::string seed="QXG-BITGET-EXTERNAL-OID-1";append_scope(seed,p.path);
                for(const std::string_view v:{std::string_view(scope.principal),std::string_view(scope.exchange),std::string_view(scope.profile),std::string_view(scope.account),std::string_view(scope.environment),uid,std::string_view(scope.command_id)})append_scope(seed,v);
                auto hash=access::digest(seed);if(!hash)return std::unexpected(hash.error());const auto oid=hash->substr(0,32);
                const auto* key=p.path=="/api/v3/earn/cashplus/subscribe"?"idempotentNo":"clientOid";
                if(data.if_contains(key)&&field(data,key)!=oid)return std::unexpected(Status::invalid_request);
                data[key]=oid;reference="external-oid."+oid;
            }else if(p.path.starts_with("/api/v3/trade/grid/")&&data.if_contains("botId")){
                const auto bot=field(data,"botId");if(!valid_identifier(bot,64U))return std::unexpected(Status::invalid_request);
                reference="bot."+std::string(bot);
            }
            auto canonical=canonical_json(*doc);
            if(p.path=="/api/v3/earn/cashplus/subscribe"||p.path=="/api/v3/trade/place-strategy-order"){
                auto exact=exact_numeric_wire(canonical,p.path=="/api/v3/earn/cashplus/subscribe",p.path=="/api/v3/trade/place-strategy-order");
                if(!exact)return std::unexpected(Status::invalid_request);
                p.body=std::move(*exact);
            }else p.body=bj::serialize(canonical);
            if(reference.empty()){
                auto hash=access::digest(p.body);if(!hash)return std::unexpected(hash.error());reference="external."+*hash;
            }
            return reference;
        }
        // Полная SHA-256 инструмента привязывает evidence к symbol,
        // не сохраняя торговые параметры в журнале. Старый codec не меняем.
        std::optional<std::pair<std::string_view,std::string_view>> batch_child(std::string_view token){
            const auto dot=token.rfind('.');if(dot==token.npos)return {};
            const auto order=token.substr(0,dot),symbol=token.substr(dot+1U);
            if(symbol.size()!=64U||!std::ranges::all_of(symbol,[](char c){return hex_digits.find(c)!=hex_digits.npos;})||!parse_order_ref(order))return {};
            return std::pair{order,symbol};
        }
        std::expected<std::vector<std::string>,Status> expand_batch(std::string_view reference){
            if(!reference.starts_with("b.")||!valid_identifier(reference,access::reconciliation_reference_limit))return std::unexpected(Status::invalid_request);
            reference.remove_prefix(2);std::vector<std::string> refs;
            std::set<std::string_view> unique;
            while(!reference.empty()){
                const auto end=reference.find('_');const auto item=reference.substr(0,end);
                const auto child=batch_child(item);
                if(refs.size()>=20U||!child||!unique.insert(child->first).second)return std::unexpected(Status::invalid_request);
                refs.emplace_back(item);
                if(end==reference.npos)break;
                reference.remove_prefix(end+1U);if(reference.empty())return std::unexpected(Status::invalid_request);
            }
            if(refs.empty())return std::unexpected(Status::invalid_request);
            return refs;
        }
        // Каждый дочерний clientOid связан с immutable command scope и
        // индексом. Порядок массива важен, порядок ключей объекта — нет.
        std::expected<std::string,Status> bind_batch(catalog::PreparedHttp& p,const CommandScope& scope,std::string_view uid){
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=8;limits.max_nodes=4096U;
            auto doc=qxs::parse_json(p.body,limits);
            const bool place=p.path=="/api/v3/trade/place-batch";
            if((!place&&p.path!="/api/v3/trade/cancel-batch")||!doc||!doc->is_array()||doc->as_array().empty()||doc->as_array().size()>20U||!valid_identifier(uid)||!valid_identifier(scope.command_id))return std::unexpected(Status::invalid_request);
            std::string ns="QXG-BITGET-BATCH-1";
            for(const std::string_view v:{std::string_view(scope.principal),std::string_view(scope.exchange),std::string_view(scope.profile),std::string_view(scope.account),std::string_view(scope.environment),uid,std::string_view(scope.command_id)})append_scope(ns,v);
            bj::array canonical_rows;std::string reference="b.";
            std::set<std::string,std::less<>> unique;
            for(std::size_t i=0;i<doc->as_array().size();++i){
                const auto* row=doc->as_array()[i].if_object();if(!row)return std::unexpected(Status::invalid_request);
                const auto category=field(*row,"category");if(!category_valid(category))return std::unexpected(Status::invalid_request);
                if(i!=0&&category!=field(doc->as_array().front().as_object(),"category"))return std::unexpected(Status::invalid_request);
                std::string child;std::map<std::string,bj::value,std::less<>> ordered;
                for(const auto& kv:*row)ordered.emplace(std::string(kv.key().data(),kv.key().size()),kv.value());
                if(place){
                    auto seed=ns;append_scope(seed,std::to_string(i));auto hash=access::digest(seed);
                    if(!hash||hash->size()!=64U)return std::unexpected(Status::internal_error);
                    const auto oid=hash->substr(0,32);
                    if(row->if_contains("clientOid")&&field(*row,"clientOid")!=oid)return std::unexpected(Status::invalid_request);
                    ordered.insert_or_assign("clientOid",oid);child="p."+std::string(category)+"."+oid;
                }else{
                    const auto order=field(*row,"orderId"),client=field(*row,"clientOid");
                    if(order.empty()==client.empty())return std::unexpected(Status::invalid_request);
                    if(order_id_valid(order))child="o."+std::string(category)+"."+std::string(order);
                    else if(oid_valid(client))child="c."+std::string(category)+"."+hex_id(client);
                    else return std::unexpected(Status::invalid_request);
                }
                if(!unique.insert(child).second)return std::unexpected(Status::invalid_request);
                const auto symbol=field(*row,"symbol");if(!valid_identifier(symbol,64U))return std::unexpected(Status::invalid_request);
                auto symbol_hash=access::digest(symbol);if(!symbol_hash)return std::unexpected(symbol_hash.error());
                child+='.';child+=*symbol_hash;
                if(i!=0)reference+='_';
                reference+=child;bj::object sorted;
                for(auto& [key,value]:ordered)sorted.emplace(key,std::move(value));
                canonical_rows.push_back(std::move(sorted));
            }
            if(!expand_batch(reference))return std::unexpected(Status::invalid_request);
            p.body=bj::serialize(canonical_rows);return reference;
        }
        std::expected<std::string,Status> order_query(std::string_view token){
            auto ref=parse_order_ref(token);if(!ref)return std::unexpected(Status::invalid_request);
            return bj::serialize(bj::object{{ref->kind=='o'?"orderId":"clientOid",ref->id}});
        }
        CommandState order_evidence(const execution::HttpResult& result,std::string_view token){
            auto ref=parse_order_ref(token);
            if(!ref||result.status!=Status::ok||result.delivery!=DeliveryState::response_received||!result.payload||
               !result.payload->json_valid||result.payload->exchange_code!=std::optional<std::string>{"00000"})return CommandState::unknown_outcome;
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=16;limits.max_nodes=4096U;
            const auto parsed=qxs::parse_json(result.payload->raw,limits);
            if(!parsed||!parsed->is_object())return CommandState::unknown_outcome;
            const auto* data=parsed->as_object().if_contains("data");if(!data||!data->is_object())return CommandState::unknown_outcome;
            const auto& d=data->as_object();
            if(field(d,"category")!=ref->category||!order_id_valid(field(d,"orderId"))||
                field(d,ref->kind=='o'?"orderId":"clientOid")!=ref->id)return CommandState::unknown_outcome;
            const auto state=field(d,"orderStatus");
            // Placement is confirmed as existence of the exact order, not as
            // execution of its quantity. Cancel requires actual cancelled.
            if(ref->kind=='p'){
                if(state=="live"||state=="new"||state=="partially_filled"||state=="filled"||state=="cancelled")return CommandState::confirmed;
            }else if(state=="cancelled")return CommandState::confirmed;
            return CommandState::unknown_outcome;
        }
        std::expected<std::string,Status> batch_order_query(std::string_view token){
            auto child=batch_child(token);if(!child)return std::unexpected(Status::invalid_request);
            return order_query(child->first);
        }
        CommandState batch_order_evidence(const execution::HttpResult& result,std::string_view token){
            auto child=batch_child(token);if(!child||order_evidence(result,child->first)!=CommandState::confirmed)return CommandState::unknown_outcome;
            qxs::JsonLimits limits;limits.max_bytes=65536U;limits.max_depth=16;limits.max_nodes=4096U;
            auto parsed=qxs::parse_json(result.payload->raw,limits);
            if(!parsed||!parsed->is_object())return CommandState::unknown_outcome;
            const auto* data=parsed->as_object().if_contains("data");if(!data||!data->is_object())return CommandState::unknown_outcome;
            const auto symbol=field(data->as_object(),"symbol");if(symbol.empty())return CommandState::unknown_outcome;
            const auto hash=access::digest(symbol);
            return hash&&*hash==child->second?CommandState::confirmed:CommandState::unknown_outcome;
        }
        // Нормализация для evidence; на проводе сохраняется исходная сумма.
        std::optional<std::string> transfer_amount(std::string_view amount){
            if(amount.empty()||amount.size()>64U||amount.front()=='.'||amount.back()=='.')return {};
            bool dot=false,nonzero=false;
            for(char c:amount){if(c=='.'&&!dot){dot=true;continue;}if(c<'0'||c>'9')return {};nonzero|=c!='0';}
            if(!nonzero)return {};
            while(amount.size()>1U&&amount.front()=='0'&&amount[1]!='.')amount.remove_prefix(1);
            if(dot){while(amount.back()=='0')amount.remove_suffix(1);if(amount.back()=='.')amount.remove_suffix(1);}
            return std::string(amount);
        }
        bool transfer_uid(std::string_view uid) noexcept {
            return !uid.empty()&&uid.size()<=20U&&std::ranges::all_of(uid,[](char c){return c>='0'&&c<='9';});
        }
        std::string_view transfer_type(std::string_view s) noexcept {
            // В описании history unified, в официальном примере uta.
            if(s=="uta"||s=="unified")return "uta";
            return s=="spot"?s:std::string_view{};
        }
        std::optional<std::string> transfer_digest(const bj::object& data){
            const auto from=transfer_type(field(data,"fromType")),to=transfer_type(field(data,"toType"));
            auto amount=transfer_amount(field(data,"amount"));auto coin=std::string(field(data,"coin"));
            if(from.empty()||to.empty()||!amount||!valid_identifier(coin,32U))return {};
            for(char& c:coin)if(c>='a'&&c<='z')c=static_cast<char>(c-'a'+'A');
            std::string ns="QXG-BITGET-TRANSFER-EVIDENCE-1";
            for(std::string_view value:{from,to,std::string_view(*amount),std::string_view(coin)})append_scope(ns,value);
            auto hex=access::digest(ns);if(!hex)return {};
            auto bytes=qxs::encoding::hex_decode(*hex);if(!bytes)return {};
            auto result=qxs::encoding::base64_encode(*bytes,qxs::encoding::Base64::url_unpadded);
            if(!result||result->size()!=43U)return {};
            return std::move(*result);
        }
        struct TransferReference {char kind;std::string_view oid,from,to,hash;};
        std::optional<TransferReference> parse_transfer_ref(std::string_view ref){
            if(ref.size()<2U||ref[1]!='.'||(ref[0]!='m'&&ref[0]!='s')||!valid_identifier(ref,access::single_reference_limit))return {};
            const char kind=ref[0];ref.remove_prefix(2);std::array<std::string_view,4> parts{};
            for(std::size_t i=0;i<parts.size();++i){const auto dot=ref.find('.');
                if(i+1U==parts.size()){if(dot!=ref.npos)return {};parts[i]=ref;}
                else{if(dot==ref.npos)return {};parts[i]=ref.substr(0,dot);ref.remove_prefix(dot+1U);}}
            if(parts[0].size()!=32U||!std::ranges::all_of(parts[0],[](char c){return hex_digits.find(c)!=hex_digits.npos;})||
                !transfer_uid(parts[1])||!transfer_uid(parts[2])||parts[3].size()!=43U)return {};
            auto decoded=qxs::encoding::base64_decode(parts[3],qxs::encoding::Base64::url_unpadded,32U);
            if(!decoded||decoded->size()!=32U)return {};
            return TransferReference{kind,parts[0],parts[1],parts[2],parts[3]};
        }
        std::expected<std::string,Status> bind_transfer(catalog::PreparedHttp& p,const CommandScope& scope,std::string_view uid){
            auto doc=qxs::parse_json(p.body);const bool sub=p.path=="/api/v3/account/sub-transfer";
            if((!sub&&p.path!="/api/v3/account/transfer")||!doc||!doc->is_object()||!transfer_uid(uid)||!valid_identifier(scope.command_id))return std::unexpected(Status::invalid_request);
            auto& data=doc->as_object();const std::string from(sub?field(data,"fromUserId"):uid),to(sub?field(data,"toUserId"):uid);
            auto hash=transfer_digest(data);if(!hash||!transfer_uid(from)||!transfer_uid(to))return std::unexpected(Status::invalid_request);
            std::string ns="QXG-BITGET-TRANSFER-1";
            for(std::string_view value:{std::string_view(scope.principal),std::string_view(scope.exchange),std::string_view(scope.profile),std::string_view(scope.account),std::string_view(scope.environment),uid,std::string_view(scope.command_id)})append_scope(ns,value);
            auto digest=access::digest(ns);if(!digest||digest->size()!=64U)return std::unexpected(Status::internal_error);
            const auto oid=digest->substr(0,32);if(data.if_contains("clientOid")&&field(data,"clientOid")!=oid)return std::unexpected(Status::invalid_request);
            const auto ref=std::string(from==uid?"m.":"s.")+oid+"."+from+"."+to+"."+*hash;
            if(!parse_transfer_ref(ref))return std::unexpected(Status::invalid_request);
            const auto borrow=data.if_contains("allowBorrow")?std::string(field(data,"allowBorrow")):std::string("no");
            data.stable_erase("clientOid");data.stable_erase("allowBorrow");data["clientOid"]=oid;data["allowBorrow"]=borrow;
            p.body=bj::serialize(data);return ref;
        }
        bool transfer_authorized(const access::Authorization& authz,std::string_view token,bool sub){
            const auto ref=parse_transfer_ref(token);
            if(!ref||!authz.account||!authz.grant||authz.account->id!=authz.account->master||(ref->kind=='m')!=(ref->from==authz.account->uid))return false;
            if(!sub)return ref->from==authz.account->uid&&ref->to==authz.account->uid;
            return authz.grant->transfer_pairs.contains({std::string(ref->from),std::string(ref->to)});
        }
        std::expected<std::string,Status> transfer_query(std::string_view token){
            auto ref=parse_transfer_ref(token);if(!ref)return std::unexpected(Status::invalid_request);
            bj::object params{{"clientOid",ref->oid},{"role","initiator"},{"limit","100"}};
            if(ref->kind=='s')params["subUid"]=ref->from;
            return bj::serialize(params);
        }
        CommandState transfer_evidence(const execution::HttpResult& result,std::string_view token){
            const auto ref=parse_transfer_ref(token);
            if(!ref||result.status!=Status::ok||!result.payload||!result.payload->json_valid)return CommandState::unknown_outcome;
            qxs::JsonLimits limits;limits.max_bytes=1024U*1024U;limits.max_depth=16U;limits.max_nodes=8192U;
            const auto doc=qxs::parse_json(result.payload->raw,limits);
            if(!doc||!doc->is_object())return CommandState::unknown_outcome;
            const auto* data=doc->as_object().if_contains("data");if(!data||!data->is_object())return CommandState::unknown_outcome;
            const auto* rows=data->as_object().if_contains("list");if(!rows||!rows->is_array()||rows->as_array().size()>100U)return CommandState::unknown_outcome;
            std::optional<CommandState> terminal;
            for(const auto& row:rows->as_array()){
                if(!row.is_object())return CommandState::unknown_outcome;
                const auto& d=row.as_object();if(field(d,"clientOid")!=ref->oid)continue;
                if(terminal||field(d,"fromUserId")!=ref->from||field(d,"toUserId")!=ref->to||!order_id_valid(field(d,"transferId")))return CommandState::unknown_outcome;
                const auto hash=transfer_digest(d);if(!hash||*hash!=ref->hash)return CommandState::unknown_outcome;
                const auto status=field(d,"status");
                if(status=="Successful")terminal=CommandState::confirmed;
                else if(status=="Failed")terminal=CommandState::rejected;
                else return CommandState::unknown_outcome;
            }
            return terminal.value_or(CommandState::unknown_outcome);
        }
        // Для setter CONFIRMED означает наблюдение целевого состояния,
        // а не причинную атрибуцию конкретному HTTP запросу.
        struct SettingReference {char kind;std::string_view uid,value;};
        std::optional<SettingReference> parse_setting_ref(std::string_view token){
            if(token.size()<4U||token[1]!='.')return {};
            const auto kind=token[0];token.remove_prefix(2);const auto dot=token.find('.');
            if(dot==token.npos||!transfer_uid(token.substr(0,dot)))return {};
            const auto uid=token.substr(0,dot),value=token.substr(dot+1U);
            if((kind=='h'&&(value=="one_way_mode"||value=="hedge_mode"))||(kind=='r'&&(value=="manual"||value=="auto"))||(kind=='d'&&(value=="on"||value=="off")))return SettingReference{kind,uid,value};
            return {};
        }
        std::expected<std::string,Status> bind_setting(catalog::PreparedHttp& p,const CommandScope&,std::string_view uid){
            auto doc=qxs::parse_json(p.body);if(!doc||!doc->is_object())return std::unexpected(Status::invalid_request);
            const auto& data=doc->as_object();char kind;std::string_view value;
            if(p.path=="/api/v3/account/set-hold-mode"){kind='h';value=field(data,"holdMode");}
            else if(p.path=="/api/v3/account/set-repay-mode"){kind='r';value=field(data,"repayMode");}
            else if(p.path=="/api/v3/account/switch-deduct"){kind='d';value=field(data,"deduct");}
            else return std::unexpected(Status::invalid_request);
            auto token=std::string(1,kind)+"."+std::string(uid)+"."+std::string(value);
            if(!parse_setting_ref(token))return std::unexpected(Status::invalid_request);
            return token;
        }
        std::expected<std::string,Status> setting_query(std::string_view token){
            if(!parse_setting_ref(token))return std::unexpected(Status::invalid_request);
            return std::string("{}");
        }
        bool setting_authorized(const access::Authorization& authz,std::string_view token,char kind){
            const auto ref=parse_setting_ref(token);return ref&&ref->kind==kind&&authz.account&&ref->uid==authz.account->uid;
        }
        CommandState setting_evidence(const execution::HttpResult& result,std::string_view token){
            const auto ref=parse_setting_ref(token);
            if(!ref||result.status!=Status::ok||!result.payload||!result.payload->json_valid)return CommandState::unknown_outcome;
            qxs::JsonLimits limits;limits.max_bytes=1024U*1024U;limits.max_depth=16;limits.max_nodes=32768U;
            const auto doc=qxs::parse_json(result.payload->raw,limits);
            if(!doc||!doc->is_object())return CommandState::unknown_outcome;
            const auto* data=doc->as_object().if_contains("data");if(!data||!data->is_object())return CommandState::unknown_outcome;
            const auto& d=data->as_object();if(ref->kind!='d'&&field(d,"uid")!=ref->uid)return CommandState::unknown_outcome;
            return field(d,ref->kind=='h'?"holdMode":ref->kind=='r'?"repayMode":"deduct")==ref->value?CommandState::confirmed:CommandState::unknown_outcome;
        }
        using reviewed::Reviewed;
        using reviewed::reads;
        using reviewed::post_reads;
        using reviewed::writes;
        using reviewed::transfers;
        using reviewed::settings;
        using reviewed::external_write;
        using reviewed::external_admin;
        using reviewed::external_transfer;
        using reviewed::external_get_admin;
        using reviewed::external_withdraw;
        using reviewed::external_credential;
        using reviewed::external_get_credential;
        using reviewed::external_query_write;
        using reviewed::external_query_withdraw;
    }
    std::expected<SignedFields,Status> sign_rest(const catalog::PreparedHttp& p,qxs::crypto::ByteView material,access::SigningTime time){
        try{
            const bool demo=p.identity.environment==Environment::demo;
            const bool read=p.identity.effect==Effect::read&&p.method==catalog::Method::get&&p.body.empty()&&p.content_type.empty();
            const bool post_read=p.identity.effect==Effect::read&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                std::ranges::any_of(post_reads,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const bool write=p.identity.effect==Effect::write&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                (std::ranges::any_of(writes,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;})||
                 std::ranges::any_of(external_write,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;}));
            const bool transfer=p.identity.effect==Effect::transfer&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                (std::ranges::any_of(transfers,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;})||
                 std::ranges::any_of(external_transfer,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;}));
            const bool setting=p.identity.effect==Effect::admin&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                (std::ranges::any_of(settings,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;})||
                 std::ranges::any_of(external_admin,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;}));
            const bool withdraw=p.identity.effect==Effect::withdraw&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&std::ranges::any_of(external_withdraw,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const bool get_admin=p.identity.effect==Effect::admin&&p.method==catalog::Method::get&&p.body.empty()&&p.content_type.empty()&&
                std::ranges::any_of(external_get_admin,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const auto match=[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;};
            const bool credential=p.identity.effect==Effect::credential&&
                ((p.method==catalog::Method::post&&p.query.empty()&&!p.body.empty()&&p.content_type=="application/json"&&std::ranges::any_of(external_credential,match))||
                 (p.method==catalog::Method::get&&p.body.empty()&&p.content_type.empty()&&!p.query.empty()&&std::ranges::any_of(external_get_credential,match)));
            const bool query_write=p.method==catalog::Method::post&&p.body.empty()&&p.content_type.empty()&&!p.query.empty()&&
                ((p.identity.effect==Effect::write&&std::ranges::any_of(external_query_write,match))||
                 (p.identity.effect==Effect::withdraw&&std::ranges::any_of(external_query_withdraw,match)));
            if(p.identity.exchange!="bitget"||p.identity.profile!=(demo?"uta-v3-demo":"uta-v3")||(!demo&&p.identity.environment!=Environment::live)||
                p.identity.access!=Access::private_account||(!read&&!write&&!post_read&&!transfer&&!setting&&!withdraw&&!get_admin&&!credential&&!query_write)||
                p.origin!="https://api.bitget.com"||!p.path.starts_with("/api/v3/")||(demo?p.headers!=std::vector<std::pair<std::string,std::string>>{{"paptrading","1"}}:!p.headers.empty())||
                time.timestamp_ms<946684800000LL||time.timestamp_ms>4102444800000LL||time.uncertainty<0ms||time.uncertainty>2s)
                return std::unexpected(Status::config_error);
            const auto key=parse(material,demo);if(!key)return std::unexpected(Status::auth_failed);
            const bool repeated_status=read&&((p.identity.id=="bitget.uta.stockplus.trade.today-orders"&&p.path=="/api/v3/stockplus/trade/today-orders")||(p.identity.id=="bitget.uta.stockplus.trade.history-orders"&&p.path=="/api/v3/stockplus/trade/history-orders"));
            auto query=ordered_query(p.query,repeated_status);if(!query)return std::unexpected(Status::invalid_request);
            const auto ts=std::to_string(time.timestamp_ms);
            auto preimage=ts+(p.method==catalog::Method::get?"GET":"POST")+p.path+(query->empty()?std::string{}:"?"+*query)+p.body;
            struct WipePreimage {std::string& value;~WipePreimage(){if(!value.empty())OPENSSL_cleanse(value.data(),value.size());}} wipe_preimage{preimage};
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
            SignedFields out{std::move(*query),p.body, {}};
            // Существующий PrivateExecutor очищает signed fields после
            // admission. Не логируем credential или signature ни в одном пути.
            out.headers.reserve(5);
            if(demo)out.headers.emplace_back("paptrading","1");
            out.headers.emplace_back("ACCESS-KEY",std::string(key->key));
            out.headers.emplace_back("ACCESS-PASSPHRASE",std::string(key->passphrase));
            out.headers.emplace_back("ACCESS-TIMESTAMP",ts);
            out.headers.emplace_back("ACCESS-SIGN",std::move(*encoded));
            return out;
        }catch(const std::bad_alloc&){return std::unexpected(Status::overloaded);}
        catch(...){return std::unexpected(Status::auth_failed);}
    }
    static std::expected<execution::WsLoginRequest,Status> ws_login(qxs::crypto::ByteView material,
        access::SigningTime time,std::uint64_t token,bool demo){
        try{
            if(!token||time.timestamp_ms<946684800000LL||time.timestamp_ms>4102444800000LL||
                time.uncertainty<0ms||time.uncertainty>2s)return std::unexpected(Status::config_error);
            auto key=parse(material,demo);if(!key)return std::unexpected(Status::auth_failed);
            const auto ts=std::to_string(time.timestamp_ms);
            const auto preimage=ts+"GET/user/verify";
            qxs::Result<qxs::crypto::Bytes> signature=std::unexpected(std::make_error_code(std::errc::invalid_argument));
            if(key->algorithm=="HMAC-SHA256")signature=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,
                qxs::encoding::bytes(key->secret),qxs::encoding::bytes(preimage));
            else {
                auto rsa=qxs::crypto::Key::private_pem(key->secret);
                if(!rsa||rsa->kind()!=qxs::crypto::KeyKind::rsa||!rsa->has_private())return std::unexpected(Status::auth_failed);
                signature=rsa->sign(qxs::crypto::Signature::rsa_pkcs1_sha256,qxs::encoding::bytes(preimage));
            }
            if(!signature)return std::unexpected(Status::auth_failed);
            WipeBytes wipe{*signature};auto encoded=qxs::encoding::base64_encode(*signature);
            if(!encoded)return std::unexpected(Status::auth_failed);
            // Локальный срок обновления контекста, не обещание provider TTL.
            auto message=bj::serialize(bj::object{{"op","login"},{"args",bj::array{bj::object{
                {"apiKey",key->key},{"passphrase",key->passphrase},{"timestamp",ts},{"sign",*encoded}}}}});
            OPENSSL_cleanse(encoded->data(),encoded->size());
            return execution::WsLoginRequest{token,std::move(message),"login",30min};
        }catch(const std::bad_alloc&){return std::unexpected(Status::overloaded);}
        catch(...){return std::unexpected(Status::auth_failed);}
    }
    std::expected<execution::WsLoginRequest,Status> sign_ws_login(qxs::crypto::ByteView material,access::SigningTime time,std::uint64_t token){return ws_login(material,time,token,false);}
    std::expected<execution::WsLoginRequest,Status> sign_demo_ws_login(qxs::crypto::ByteView material,access::SigningTime time,std::uint64_t token){return ws_login(material,time,token,true);}
    std::shared_ptr<const access::PrivateContracts> private_rest_contracts(){
        auto out=std::make_shared<access::PrivateContracts>();
        for(const auto& row:reads){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=catalog::Method::get;c.effect=Effect::read;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:post_reads){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            // POST calculation is a read: no journal reservation, no retry.
            c.method=catalog::Method::post;c.effect=Effect::read;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:writes){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::write;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            const bool batch=c.path=="/api/v3/trade/place-batch"||c.path=="/api/v3/trade/cancel-batch";
            c.bind_write=batch?bind_batch:bind_order;
            // ACK, ambiguous errors and even "not found" are never terminal.
            c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            c.reconciliation=access::ReconciliationRule{demo?"bitget.uta.demo.trade.order-info":"bitget.uta.trade.order-info",order_query,order_evidence,{}};
            if(batch){
                const bool place=c.path=="/api/v3/trade/place-batch";
                c.reconciliation->expand_references=[place](std::string_view token)->std::expected<std::vector<std::string>,Status>{
                    auto refs=expand_batch(token);if(!refs)return refs;
                    std::string category;
                    for(const auto& item:*refs){auto child=batch_child(item);if(!child)return std::unexpected(Status::invalid_request);
                        auto order=parse_order_ref(child->first);if(!order||(order->kind=='p')!=place)return std::unexpected(Status::invalid_request);
                        if(category.empty())category=order->category;else if(category!=order->category)return std::unexpected(Status::invalid_request);
                    }
                    return refs;
                };
                c.reconciliation->parameters=batch_order_query;c.reconciliation->evidence=batch_order_evidence;
            }
            else c.reconciliation->compatible_revisions={"bitget-2026-12-13-r11","bitget-2026-12-13-r12","bitget-2026-12-13-r13","bitget-2026-12-13-r14","bitget-2026-12-14-r15"};
            if(batch)c.reconciliation->compatible_revisions={"bitget-2026-12-13-r13","bitget-2026-12-13-r14","bitget-2026-12-14-r15"};
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-14-r16");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-14-r17");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-14-r18");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-14-r19");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-15-r20");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-15-r21");
            c.reconciliation->compatible_revisions.emplace("bitget-2026-12-15-r23");
            if(demo)c.reconciliation->compatible_revisions.clear();
            for(const auto* prior:previous_revisions)c.reconciliation->compatible_revisions.emplace(prior);
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:transfers){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::transfer;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.bind_write=bind_transfer;c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            c.reconciliation=access::ReconciliationRule{"bitget.uta.account.sub-transfer-record",transfer_query,transfer_evidence,{}};
            const bool sub=c.path=="/api/v3/account/sub-transfer";
            c.reconciliation->compatible_revisions={"bitget-2026-12-14-r15","bitget-2026-12-14-r16","bitget-2026-12-14-r17","bitget-2026-12-14-r18","bitget-2026-12-14-r19","bitget-2026-12-15-r20","bitget-2026-12-15-r21","bitget-2026-12-15-r23"};
            for(const auto* prior:previous_revisions)c.reconciliation->compatible_revisions.emplace(prior);
            c.reconciliation->authorize_reference=[sub](const access::Authorization& authz,std::string_view ref){return transfer_authorized(authz,ref,sub);};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:settings){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::admin;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.bind_write=bind_setting;c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            const char kind=c.path=="/api/v3/account/switch-deduct"?'d':c.path=="/api/v3/account/set-repay-mode"?'r':'h';
            c.reconciliation=access::ReconciliationRule{kind=='d'?"bitget.uta.account.deduct-info":"bitget.uta.account.settings",setting_query,setting_evidence,{}};
            c.reconciliation->compatible_revisions={"bitget-2026-12-14-r15","bitget-2026-12-14-r16","bitget-2026-12-14-r17","bitget-2026-12-14-r18","bitget-2026-12-14-r19","bitget-2026-12-15-r20","bitget-2026-12-15-r21","bitget-2026-12-15-r23"};
            for(const auto* prior:previous_revisions)c.reconciliation->compatible_revisions.emplace(prior);
            c.reconciliation->authorize_reference=[kind](const access::Authorization& authz,std::string_view ref){return setting_authorized(authz,ref,kind);};
            out->emplace(c.operation,std::move(c));
        }
        const auto add_external=[&](const Reviewed& row,Effect effect,catalog::Method method=catalog::Method::post){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=method;c.effect=effect;c.environment=demo?Environment::demo:Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.bind_write=bind_external;c.external_reconciliation=true;
            // Fixed loans first appear in r26 and have no legacy fingerprints.
            if(c.path.starts_with("/api/v3/account/fixed-loan/")){
                out->emplace(c.operation,std::move(c));
                return;
            }
            // All r20 external REST contracts are unchanged in r21.
            c.external_compatible_revisions.emplace("bitget-2026-12-15-r20");
            c.external_compatible_revisions.emplace("bitget-2026-12-15-r21");
            c.external_compatible_revisions.emplace("bitget-2026-12-15-r23");
            if(demo)c.external_compatible_revisions.clear();
            for(const auto* prior:previous_revisions)c.external_compatible_revisions.emplace(prior);
            // Точный список принятых external-контрактов r18. Новые операции
            // не наследуют совместимость только по совпадению префикса.
            constexpr std::string_view r18_ids[]{
                "bitget.uta.trade.grid.add-investment",
                "bitget.uta.trade.grid.close-bot",
                "bitget.uta.trade.grid.create-bot",
                "bitget.uta.trade.grid.create-neutral-bot",
                "bitget.uta.trade.grid.modify-bot",
                "bitget.uta.trade.grid.modify-grid-interval",
                "bitget.uta.trade.grid.modify-neutral-bot",
                "bitget.uta.trade.grid.modify-neutral-grid-interval",
                "bitget.uta.trade.cancel-symbol-order",
                "bitget.uta.trade.close-positions",
                "bitget.uta.trade.countdown-cancel-all",
                "bitget.uta.account.set-margin",
                "bitget.uta.account.borrow",
                "bitget.uta.account.repay",
                "bitget.uta.account.deposit-account",
                "bitget.uta.cfd.account.transfer",
                "bitget.uta.cfd.trade.cancel-all",
                "bitget.uta.cfd.trade.cancel-order",
                "bitget.uta.cfd.trade.close-all-positions",
                "bitget.uta.cfd.trade.close-positions",
                "bitget.uta.cfd.trade.modify-order",
                "bitget.uta.cfd.trade.place-order",
                "bitget.uta.copy.futures.cancel-tpsl",
                "bitget.uta.copy.futures.close-all",
                "bitget.uta.copy.futures.close-positions",
                "bitget.uta.copy.futures.copy-transfer",
                "bitget.uta.copy.futures.follower-settings",
                "bitget.uta.copy.futures.modify-follower-settings",
                "bitget.uta.copy.futures.modify-tpsl",
                "bitget.uta.copy.futures.place-tpsl",
                "bitget.uta.copy.futures.transfer",
                "bitget.uta.copy.futures.unfollow",
                "bitget.uta.loan.borrow",
                "bitget.uta.loan.repay",
                "bitget.uta.loan.revise-pledge",
            };
            constexpr std::string_view r19_ids[]{
                "bitget.uta.account.add-groups-members",
                "bitget.uta.account.adjust-account-mode",
                "bitget.uta.account.borrow",
                "bitget.uta.account.create-stp-groups",
                "bitget.uta.account.deposit-account",
                "bitget.uta.account.remove-groups-members",
                "bitget.uta.account.repay",
                "bitget.uta.account.set-collateral-type",
                "bitget.uta.account.set-leverage",
                "bitget.uta.account.set-margin",
                "bitget.uta.cfd.account.transfer",
                "bitget.uta.cfd.trade.cancel-all",
                "bitget.uta.cfd.trade.cancel-order",
                "bitget.uta.cfd.trade.close-all-positions",
                "bitget.uta.cfd.trade.close-positions",
                "bitget.uta.cfd.trade.modify-order",
                "bitget.uta.cfd.trade.place-order",
                "bitget.uta.convert.small-assets-trade",
                "bitget.uta.copy.futures.cancel-tpsl",
                "bitget.uta.copy.futures.close-all",
                "bitget.uta.copy.futures.close-positions",
                "bitget.uta.copy.futures.copy-transfer",
                "bitget.uta.copy.futures.follower-settings",
                "bitget.uta.copy.futures.modify-follower-settings",
                "bitget.uta.copy.futures.modify-tpsl",
                "bitget.uta.copy.futures.place-tpsl",
                "bitget.uta.copy.futures.transfer",
                "bitget.uta.copy.futures.unfollow",
                "bitget.uta.earn.cashplus.redeem",
                "bitget.uta.earn.elite-redeem",
                "bitget.uta.earn.elite-subscribe",
                "bitget.uta.earn.savings.redeem",
                "bitget.uta.earn.savings.subscribe",
                "bitget.uta.earn.sharkfin.subscribe",
                "bitget.uta.loan.borrow",
                "bitget.uta.loan.repay",
                "bitget.uta.loan.revise-pledge",
                "bitget.uta.stockplus.asset.transfer",
                "bitget.uta.stockplus.trade.cancel-order",
                "bitget.uta.stockplus.trade.modify-order",
                "bitget.uta.stockplus.trade.place-order",
                "bitget.uta.trade.batch-modify-order",
                "bitget.uta.trade.cancel-strategy-order",
                "bitget.uta.trade.cancel-symbol-order",
                "bitget.uta.trade.close-positions",
                "bitget.uta.trade.countdown-cancel-all",
                "bitget.uta.trade.grid.add-investment",
                "bitget.uta.trade.grid.close-bot",
                "bitget.uta.trade.grid.create-bot",
                "bitget.uta.trade.grid.create-neutral-bot",
                "bitget.uta.trade.grid.modify-bot",
                "bitget.uta.trade.grid.modify-grid-interval",
                "bitget.uta.trade.grid.modify-neutral-bot",
                "bitget.uta.trade.grid.modify-neutral-grid-interval",
                "bitget.uta.trade.modify-order",
                "bitget.uta.trade.modify-strategy-order",
                "bitget.uta.user.create-custody-sub",
                "bitget.uta.user.create-sub",
                "bitget.uta.user.delete-sub",
                "bitget.uta.user.freeze-sub",
                "bitget.uta.user.set-rate-limit-quota",
            };
            if(std::ranges::find(r19_ids,c.operation)!=std::end(r19_ids))c.external_compatible_revisions.emplace("bitget-2026-12-14-r19");
            if(std::ranges::find(r18_ids,c.operation)!=std::end(r18_ids))c.external_compatible_revisions.emplace("bitget-2026-12-14-r18");
            if(c.path=="/api/v3/account/adjust-account-mode"||c.path=="/api/v3/user/delete-sub"||c.path=="/api/v3/user/freeze-sub"||
                c.path=="/api/v3/account/add-groups-members"||c.path=="/api/v3/account/remove-groups-members"||c.path=="/api/v3/user/set-rate-limit-quota"||
                c.path=="/api/v3/account/move-positions"||c.path=="/api/v3/account/sub-master-transfer"||c.path=="/api/v3/ins-loan/bind-uid"||
                c.path=="/api/v3/broker/modify-sub"||c.path=="/api/v3/broker/modify-subaccount-email"||c.path=="/api/v3/broker/sub-deposit-address"||c.path=="/api/v3/account/sub-deposit-address")
                c.authorize_request=scoped_admin;
            if(c.path=="/api/v3/account/withdrawal"||c.path=="/api/v3/broker/sub-withdrawal")c.authorize_request=scoped_withdrawal;
            // Только неизменные контракты принятого r17.
            if(c.operation=="bitget.uta.trade.grid.add-investment"||
               c.operation=="bitget.uta.trade.grid.close-bot"||
               c.operation=="bitget.uta.trade.grid.create-bot"||
               c.operation=="bitget.uta.trade.grid.create-neutral-bot"||
               c.operation=="bitget.uta.trade.grid.modify-bot"||
               c.operation=="bitget.uta.trade.grid.modify-grid-interval"||
               c.operation=="bitget.uta.trade.grid.modify-neutral-bot"||
               c.operation=="bitget.uta.trade.grid.modify-neutral-grid-interval"||
               c.operation=="bitget.uta.trade.cancel-symbol-order"||
               c.operation=="bitget.uta.trade.close-positions"||
               c.operation=="bitget.uta.trade.countdown-cancel-all"||
               c.operation=="bitget.uta.account.set-margin"||
               c.operation=="bitget.uta.account.borrow"||
               c.operation=="bitget.uta.account.repay"||
               c.operation=="bitget.uta.account.deposit-account")
                c.external_compatible_revisions.emplace("bitget-2026-12-14-r17");
            out->emplace(c.operation,std::move(c));
        };
        for(const auto& row:external_write)add_external(row,Effect::write);
        for(const auto& row:external_admin)add_external(row,Effect::admin);
        for(const auto& row:external_transfer)add_external(row,Effect::transfer);
        for(const auto& row:external_get_admin)add_external(row,Effect::admin,catalog::Method::get);
        for(const auto& row:external_withdraw)add_external(row,Effect::withdraw);
        const auto add_new=[&](const Reviewed& row,Effect effect,catalog::Method method){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";const bool demo=c.operation.starts_with("bitget.uta.demo.");c.profile=demo?"uta-v3-demo":"uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile=c.profile;c.path=row.path;c.time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";
            c.method=method;c.effect=effect;c.environment=demo?Environment::demo:Environment::live;c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{demo?"bitget.uta.demo.account.info":std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.external_reconciliation=true;
            c.external_compatible_revisions.emplace("bitget-2026-12-15-r23");
            for(const auto* prior:previous_revisions)c.external_compatible_revisions.emplace(prior);
            if(effect==Effect::credential){c.bind_write=bind_credential;c.authorize_request=scoped_credential;c.authorize_response=credential_response;}
            else c.bind_write=bind_query_command;
            out->emplace(c.operation,std::move(c));
        };
        for(const auto& row:external_credential)add_new(row,Effect::credential,catalog::Method::post);
        for(const auto& row:external_get_credential)add_new(row,Effect::credential,catalog::Method::get);
        for(const auto& row:external_query_write)add_new(row,Effect::write,catalog::Method::post);
        for(const auto& row:external_query_withdraw)add_new(row,Effect::withdraw,catalog::Method::post);
        return out;
    }
}
