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
        constexpr std::string_view auth="bitget-rest-v1", revision="bitget-2026-12-14-r15";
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
            if(!uid||!uid->is_string()||!parent||!parent->is_string()||!type||!type->is_string()||!perms||!perms->is_array()||perms->as_array().size()>128U)
                return std::unexpected(Status::auth_failed);
            const auto view=[](const bj::value& v){return std::string_view(v.as_string().data(),v.as_string().size());};
            if(view(*uid)!=account.uid||master.id!=account.master||
                (account.id==master.id?!view(*parent).empty():view(*parent)!=master.uid))return std::unexpected(Status::access_denied);
            if(view(*type)!="read-only"&&view(*type)!="read-and-write")return std::unexpected(Status::auth_failed);
            Claims claims{"signed-key"};
            if(view(*type)=="read-and-write")claims.emplace("signed-key-write");
            // Локальное подтверждение master identity, НЕ provider entitlement.
            if(account.id==master.id)claims.emplace("signed-key-master");
            for(const auto& item:perms->as_array()){
                if(!item.is_string()||item.as_string().size()>128U)return std::unexpected(Status::auth_failed);
                const auto permission=view(item);
                if(permission=="uta_mgt"){
                    claims.emplace(permission);
                    if(view(*type)=="read-and-write"){
                        claims.emplace("uta_mgt_write");
                        if(account.id==master.id)claims.emplace("uta_mgt_master_write");
                    }
                    // Только подтверждённая принадлежность ключа master.
                    if(account.id==master.id)claims.emplace("uta_mgt_master");
                }else if(permission=="copy_futures_order"||permission=="copy_futures_position"){
                    claims.emplace(permission);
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
        struct Reviewed {const char* id;const char* path;const char* permission;};
        constexpr Reviewed reads[]{
            {"bitget.uta.account.withdraw-address","/api/v3/account/withdraw-address","signed-key"},
            {"bitget.uta.stockplus.asset.account","/api/v3/stockplus/asset/account","signed-key"},
            {"bitget.uta.stockplus.asset.cash-flow","/api/v3/stockplus/asset/cash-flow","signed-key"},
            {"bitget.uta.stockplus.asset.stock-position","/api/v3/stockplus/asset/stock-position","signed-key"},
            {"bitget.uta.stockplus.asset.transfer-records","/api/v3/stockplus/asset/transfer-records","signed-key"},
            {"bitget.uta.stockplus.market.option-chain-info","/api/v3/stockplus/market/option-chain-info","signed-key"},
            {"bitget.uta.stockplus.market.option-expiry-date","/api/v3/stockplus/market/option-expiry-date","signed-key"},
            {"bitget.uta.stockplus.market.option-quote","/api/v3/stockplus/market/option-quote","signed-key"},
            {"bitget.uta.stockplus.market.option-volume","/api/v3/stockplus/market/option-volume","signed-key"},
            {"bitget.uta.stockplus.trade.max-purchase","/api/v3/stockplus/trade/max-purchase","signed-key"},
            {"bitget.uta.stockplus.trade.history-executions","/api/v3/stockplus/trade/history-executions","signed-key"},
            {"bitget.uta.stockplus.trade.history-orders","/api/v3/stockplus/trade/history-orders","signed-key"},
            {"bitget.uta.stockplus.trade.order-detail","/api/v3/stockplus/trade/order-detail","signed-key"},
            {"bitget.uta.stockplus.trade.today-executions","/api/v3/stockplus/trade/today-executions","signed-key"},
            {"bitget.uta.stockplus.trade.today-orders","/api/v3/stockplus/trade/today-orders","signed-key"},
            {"bitget.uta.stockplus.market.candlestick","/api/v3/stockplus/market/candlestick","signed-key"},
            {"bitget.uta.stockplus.market.depth","/api/v3/stockplus/market/depth","signed-key"},
            {"bitget.uta.stockplus.market.history-candlestick","/api/v3/stockplus/market/history-candlestick","signed-key"},
            {"bitget.uta.stockplus.market.intraday","/api/v3/stockplus/market/intraday","signed-key"},
            {"bitget.uta.stockplus.market.quote","/api/v3/stockplus/market/quote","signed-key"},
            {"bitget.uta.stockplus.market.static","/api/v3/stockplus/market/static","signed-key"},
            {"bitget.uta.stockplus.market.trade","/api/v3/stockplus/market/trade","signed-key"},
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
            {"bitget.uta.account.switch-status","/api/v3/account/switch-status","uta_mgt_master"},
            {"bitget.uta.account.open-interest-limit","/api/v3/account/open-interest-limit","uta_trade"},
            {"bitget.uta.cfd.account.financial-records","/api/v3/cfd/account/financial-records","uta_mgt"},
            {"bitget.uta.cfd.account.fund-detail","/api/v3/cfd/account/fund-detail","uta_mgt"},
            {"bitget.uta.cfd.account.transfer-records","/api/v3/cfd/account/transfer-records","uta_mgt_master"},
            {"bitget.uta.copy.futures.current-follower","/api/v3/copy/futures/current-follower","copy_futures_order"},
            {"bitget.uta.copy.futures.history-follower","/api/v3/copy/futures/history-follower","copy_futures_order"},
            {"bitget.uta.copy.futures.max-transferable","/api/v3/copy/futures/max-transferable","copy_futures_order"},
            {"bitget.uta.copy.futures.portfolio-overview","/api/v3/copy/futures/portfolio-overview","copy_futures_order"},
            {"bitget.uta.copy.futures.position-summary","/api/v3/copy/futures/position-summary","copy_futures_position"},
            {"bitget.uta.copy.futures.profit-details","/api/v3/copy/futures/profit-details","copy_futures_order"},
            {"bitget.uta.copy.futures.profit-summary","/api/v3/copy/futures/profit-summary","copy_futures_order"},
            {"bitget.uta.copy.futures.trading-pairs","/api/v3/copy/futures/trading-pairs","copy_futures_order"},
            {"bitget.uta.copy.futures.transfer-record","/api/v3/copy/futures/transfer-record","copy_futures_order"},
            {"bitget.uta.earn.savings.account","/api/v3/earn/savings/account","uta_mgt"},
            {"bitget.uta.earn.savings.assets","/api/v3/earn/savings/assets","uta_mgt"},
            {"bitget.uta.earn.savings.product","/api/v3/earn/savings/product","uta_mgt"},
            {"bitget.uta.earn.savings.records","/api/v3/earn/savings/records","uta_mgt"},
            {"bitget.uta.earn.savings.redeem-result","/api/v3/earn/savings/redeem-result","uta_mgt"},
            {"bitget.uta.earn.savings.subscribe-info","/api/v3/earn/savings/subscribe-info","uta_mgt"},
            {"bitget.uta.earn.savings.subscribe-result","/api/v3/earn/savings/subscribe-result","uta_mgt"},
            {"bitget.uta.earn.sharkfin.account","/api/v3/earn/sharkfin/account","uta_mgt"},
            {"bitget.uta.earn.sharkfin.assets","/api/v3/earn/sharkfin/assets","uta_mgt"},
            {"bitget.uta.earn.sharkfin.product","/api/v3/earn/sharkfin/product","uta_mgt"},
            {"bitget.uta.earn.sharkfin.records","/api/v3/earn/sharkfin/records","uta_mgt"},
            {"bitget.uta.earn.sharkfin.subscribe-info","/api/v3/earn/sharkfin/subscribe-info","uta_mgt"},
            {"bitget.uta.earn.sharkfin.subscribe-result","/api/v3/earn/sharkfin/subscribe-result","uta_mgt"},
            {"bitget.uta.ins-loan.ltv-convert","/api/v3/ins-loan/ltv-convert","uta_mgt_master"},
            {"bitget.uta.ins-loan.max-transferable","/api/v3/ins-loan/max-transferable","uta_mgt_master"},
            {"bitget.uta.ins-loan.transfered","/api/v3/ins-loan/transfered","uta_mgt_master"},
            {"bitget.uta.affiliate.customer-asset","/api/v3/affiliate/customer-asset","signed-key-master"},
            {"bitget.uta.affiliate.customer-commission","/api/v3/affiliate/customer-commission","signed-key-master"},
            {"bitget.uta.affiliate.customer-deposit","/api/v3/affiliate/customer-deposit","signed-key-master"},
            {"bitget.uta.affiliate.customer-kyc-result","/api/v3/affiliate/customer-kyc-result","signed-key-master"},
            {"bitget.uta.affiliate.customer-list","/api/v3/affiliate/customer-list","signed-key-master"},
            {"bitget.uta.affiliate.customer-trade-volume","/api/v3/affiliate/customer-trade-volume","signed-key-master"},
            {"bitget.uta.affiliate.sub-affiliate-commission","/api/v3/affiliate/sub-affiliate-commission","signed-key-master"},
            {"bitget.uta.affiliate.sub-affiliate-info","/api/v3/affiliate/sub-affiliate-info","signed-key-master"},
            {"bitget.uta.affiliate.sub-customer-list","/api/v3/affiliate/sub-customer-list","signed-key-master"},
            {"bitget.uta.broker.all-sub-deposit-withdrawal","/api/v3/broker/all-sub-deposit-withdrawal","signed-key-master"},
            {"bitget.uta.broker.commission","/api/v3/broker/commission","signed-key-master"},
            {"bitget.uta.broker.order-commission","/api/v3/broker/order-commission","signed-key-master"},
            {"bitget.uta.broker.rebate-info","/api/v3/broker/rebate-info","signed-key-master"},
            {"bitget.uta.broker.subaccount-email","/api/v3/broker/subaccount-email","signed-key-master"},
            {"bitget.uta.broker.sub-list","/api/v3/broker/sub-list","signed-key-master"},
            {"bitget.uta.broker.total-commission","/api/v3/broker/total-commission","signed-key-master"},
            {"bitget.uta.broker.trade-volume","/api/v3/broker/trade-volume","signed-key-master"},
            {"bitget.uta.p2p.balance","/api/v3/p2p/balance","signed-key"},
            {"bitget.uta.p2p.ad-info","/api/v3/p2p/ad-info","signed-key"},
            {"bitget.uta.p2p.ad-limit","/api/v3/p2p/ad-limit","signed-key"},
            {"bitget.uta.p2p.ad-list","/api/v3/p2p/ad-list","signed-key"},
            {"bitget.uta.p2p.exchange-rate","/api/v3/p2p/exchange-rate","signed-key"},
            {"bitget.uta.p2p.my-ads","/api/v3/p2p/my-ads","signed-key"},
            {"bitget.uta.p2p.all-orders","/api/v3/p2p/all-orders","signed-key"},
            {"bitget.uta.p2p.order-info","/api/v3/p2p/order-info","signed-key"},
            {"bitget.uta.p2p.pending-orders","/api/v3/p2p/pending-orders","signed-key"},
            {"bitget.uta.p2p.currencies","/api/v3/p2p/currencies","signed-key"},
            {"bitget.uta.p2p.pay-method","/api/v3/p2p/pay-method","signed-key"},
            {"bitget.uta.p2p.user-info","/api/v3/p2p/user-info","signed-key"},
        };
        constexpr Reviewed post_reads[]{
            {"bitget.uta.p2p.fee-simulate","/api/v3/p2p/fee-simulate","signed-key-write"},
            {"bitget.uta.trade.grid.validate","/api/v3/trade/grid/validate","uta_trade_write"},
            {"bitget.uta.trade.grid.validate-neutral","/api/v3/trade/grid/validate-neutral","uta_trade_write"},
            {"bitget.uta.account.max-open-available","/api/v3/account/max-open-available","uta_trade"},
        };
        constexpr Reviewed transfers[]{
            {"bitget.uta.account.transfer","/api/v3/account/transfer","uta_mgt_master_write"},
            {"bitget.uta.account.sub-transfer","/api/v3/account/sub-transfer","uta_mgt_master_write"},
        };
        constexpr Reviewed settings[]{
            {"bitget.uta.account.set-hold-mode","/api/v3/account/set-hold-mode","uta_mgt_write"},
            {"bitget.uta.account.set-repay-mode","/api/v3/account/set-repay-mode","uta_mgt_write"},
            {"bitget.uta.account.switch-deduct","/api/v3/account/switch-deduct","uta_mgt_write"},
        };
        constexpr Reviewed writes[]{
            {"bitget.uta.trade.place-batch","/api/v3/trade/place-batch","uta_trade_write"},
            {"bitget.uta.trade.cancel-batch","/api/v3/trade/cancel-batch","uta_trade_write"},
            {"bitget.uta.trade.cancel-order","/api/v3/trade/cancel-order","uta_trade_write"},
            {"bitget.uta.trade.place-order","/api/v3/trade/place-order","uta_trade_write"},
        };
    }
    std::expected<SignedFields,Status> sign_rest(const catalog::PreparedHttp& p,qxs::crypto::ByteView material,access::SigningTime time){
        try{
            const bool read=p.identity.effect==Effect::read&&p.method==catalog::Method::get&&p.body.empty()&&p.content_type.empty();
            const bool post_read=p.identity.effect==Effect::read&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                std::ranges::any_of(post_reads,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const bool write=p.identity.effect==Effect::write&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                std::ranges::any_of(writes,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const bool transfer=p.identity.effect==Effect::transfer&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                std::ranges::any_of(transfers,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            const bool setting=p.identity.effect==Effect::admin&&p.method==catalog::Method::post&&p.query.empty()&&
                !p.body.empty()&&p.content_type=="application/json"&&
                std::ranges::any_of(settings,[&](const Reviewed& row){return p.identity.id==row.id&&p.path==row.path;});
            if(p.identity.exchange!="bitget"||p.identity.profile!="uta-v3"||p.identity.environment!=Environment::live||
                p.identity.access!=Access::private_account||(!read&&!write&&!post_read&&!transfer&&!setting)||
                p.origin!="https://api.bitget.com"||!p.path.starts_with("/api/v3/")||!p.headers.empty()||
                time.timestamp_ms<946684800000LL||time.timestamp_ms>4102444800000LL||time.uncertainty<0ms||time.uncertainty>2s)
                return std::unexpected(Status::config_error);
            const auto key=parse(material);if(!key)return std::unexpected(Status::auth_failed);
            const bool repeated_status=read&&((p.identity.id=="bitget.uta.stockplus.trade.today-orders"&&p.path=="/api/v3/stockplus/trade/today-orders")||(p.identity.id=="bitget.uta.stockplus.trade.history-orders"&&p.path=="/api/v3/stockplus/trade/history-orders"));
            auto query=ordered_query(p.query,repeated_status);if(!query)return std::unexpected(Status::invalid_request);
            const auto ts=std::to_string(time.timestamp_ms);
            const auto preimage=ts+(p.method==catalog::Method::get?"GET":"POST")+p.path+(query->empty()?std::string{}:"?"+*query)+p.body;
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
            out.headers.reserve(4);
            out.headers.emplace_back("ACCESS-KEY",std::string(key->key));
            out.headers.emplace_back("ACCESS-PASSPHRASE",std::string(key->passphrase));
            out.headers.emplace_back("ACCESS-TIMESTAMP",ts);
            out.headers.emplace_back("ACCESS-SIGN",std::move(*encoded));
            return out;
        }catch(const std::bad_alloc&){return std::unexpected(Status::overloaded);}
        catch(...){return std::unexpected(Status::auth_failed);}
    }
    std::shared_ptr<const access::PrivateContracts> private_rest_contracts(){
        auto out=std::make_shared<access::PrivateContracts>();
        for(const auto& row:reads){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            c.method=catalog::Method::get;c.effect=Effect::read;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:post_reads){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            // POST calculation is a read: no journal reservation, no retry.
            c.method=catalog::Method::post;c.effect=Effect::read;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:writes){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::write;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            const bool batch=c.path=="/api/v3/trade/place-batch"||c.path=="/api/v3/trade/cancel-batch";
            c.bind_write=batch?bind_batch:bind_order;
            // ACK, ambiguous errors and even "not found" are never terminal.
            c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            c.reconciliation=access::ReconciliationRule{"bitget.uta.trade.order-info",order_query,order_evidence,{}};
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
            else c.reconciliation->compatible_revisions={"bitget-2026-12-13-r11","bitget-2026-12-13-r12","bitget-2026-12-13-r13","bitget-2026-12-13-r14"};
            if(batch)c.reconciliation->compatible_revisions={"bitget-2026-12-13-r13","bitget-2026-12-13-r14"};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:transfers){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::transfer;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.bind_write=bind_transfer;c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            c.reconciliation=access::ReconciliationRule{"bitget.uta.account.sub-transfer-record",transfer_query,transfer_evidence,{}};
            const bool sub=c.path=="/api/v3/account/sub-transfer";
            c.reconciliation->authorize_reference=[sub](const access::Authorization& authz,std::string_view ref){return transfer_authorized(authz,ref,sub);};
            out->emplace(c.operation,std::move(c));
        }
        for(const auto& row:settings){
            access::PrivateContract c;c.operation=row.id;c.exchange="bitget";c.profile="uta-v3";
            c.revision=revision;c.auth=auth;c.time_profile="uta-v3";c.path=row.path;c.time_operation="bitget.uta.market.time";
            c.method=catalog::Method::post;c.effect=Effect::admin;c.environment=Environment::live;
            c.max_sample_age=30s;c.max_uncertainty=2s;c.sign=sign_rest;
            c.binding=access::AccountProofRule{std::string(info_id),std::string(info_path),row.permission,proof_claims};
            c.bind_write=bind_setting;c.evidence=[](const execution::Inspected&){return CommandState::unknown_outcome;};
            const char kind=c.path=="/api/v3/account/switch-deduct"?'d':c.path=="/api/v3/account/set-repay-mode"?'r':'h';
            c.reconciliation=access::ReconciliationRule{kind=='d'?"bitget.uta.account.deduct-info":"bitget.uta.account.settings",setting_query,setting_evidence,{}};
            c.reconciliation->authorize_reference=[kind](const access::Authorization& authz,std::string_view ref){return setting_authorized(authz,ref,kind);};
            out->emplace(c.operation,std::move(c));
        }
        return out;
    }
}
