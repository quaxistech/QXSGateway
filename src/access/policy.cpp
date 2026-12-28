#include "access/policy.hpp"
#include "access/digest.hpp"
#include <qxs/json.hpp>
#include <qxs/encoding.hpp>
#include <qxs/secrets.hpp>
#include <openssl/crypto.h>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace quaxis::gateway::access {
    namespace {
        namespace bj=boost::json;
        void require(bool condition){if(!condition)throw std::invalid_argument("policy");}
        std::string str(const bj::value& v){require(v.is_string());return std::string(v.as_string());}
        std::string get(const bj::object& o,const char* key){return str(o.at(key));}
        std::string optional(const bj::object& o,const char* key){const auto* v=o.if_contains(key);return v?str(*v):std::string{};}
        std::string identifier(const bj::object& o,const char* key){auto s=get(o,key);require(valid_identifier(s));return s;}
        void fields(const bj::object& o,std::initializer_list<std::string_view> names){
            for(const auto& v:o)require(std::find(names.begin(),names.end(),std::string_view(v.key()))!=names.end());
        }
        std::uint64_t number(const bj::value& v,std::uint64_t max){
            std::uint64_t n=0;if(v.is_uint64())n=v.as_uint64();else{require(v.is_int64()&&v.as_int64()>=0);n=static_cast<std::uint64_t>(v.as_int64());}require(n<=max);return n;
        }
        bool hex(std::string_view s){return s.size()==64&&std::all_of(s.begin(),s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});}
        Effect effect(std::string_view s){if(s=="read")return Effect::read;if(s=="trade")return Effect::write;if(s=="transfer")return Effect::transfer;if(s=="withdraw")return Effect::withdraw;if(s=="credential")return Effect::credential;if(s=="admin")return Effect::admin;throw std::invalid_argument("effect");}
        Environment env(std::string_view s){if(s=="live")return Environment::live;if(s=="demo")return Environment::demo;throw std::invalid_argument("environment");}
        std::filesystem::path absolute(std::string_view v){std::filesystem::path p(v);require(p.is_absolute()&&v.size()<=4096&&v.find('\0')==v.npos);for(const auto& c:p)require(c!="."&&c!="..");return p;}
        const bj::array& array(const bj::object& o,const char* name,std::size_t max){const auto& a=o.at(name).as_array();require(a.size()<=max);return a;}
        bool equal_secret(std::string_view a,std::string_view b){return qxs::crypto::constant_time_equal(qxs::encoding::bytes(a),qxs::encoding::bytes(b));}
        bool same_account(const Account& a,const Account& b){return a.id==b.id&&a.master==b.master&&a.exchange==b.exchange&&a.uid==b.uid&&a.profile==b.profile&&a.environment==b.environment&&a.additional_profiles==b.additional_profiles;}
    }

    std::expected<Policy,Status> Policy::load(const std::filesystem::path& file){
        auto text=qxs::read_secret_file(file,2U*1024U*1024U);
        if(!text)return std::unexpected(Status::config_error);
        auto p=parse(*text);OPENSSL_cleanse(text->data(),text->size());if(!p)return p;
        if(auto loaded=p->credentials_.load_material();!loaded)return std::unexpected(loaded.error());
        return p;
    }
    const Account* AccountRegistry::find(std::string_view id)const{
        auto it=accounts_.find(id);return it==accounts_.end()?nullptr:&it->second;
    }
    const Account* AccountRegistry::resolve(std::string_view ref)const{
        auto it=refs_.find(ref);return it==refs_.end()?nullptr:find(it->second);
    }
    const Credential* CredentialStore::find(std::string_view id)const{
        auto it=credentials_.find(id);return it==credentials_.end()?nullptr:&it->second;
    }
    std::expected<void,Status> CredentialStore::load_material(){
        // Владеющий immutable secret для данной generation. Изменение
        // файла на диске не меняет уже принятый ключ без reload.
        try{
            std::size_t total=0;
            for(auto& [id,c]:credentials_){(void)id;auto bytes=qxs::read_secret_file(c.file,16384);
                if(!bytes||bytes->empty())return std::unexpected(Status::config_error);
                struct Cleanse {std::string& value;~Cleanse(){OPENSSL_cleanse(value.data(),value.size());}} cleanup{*bytes};
                if(bytes->size()>8U*1024U*1024U-total)return std::unexpected(Status::overloaded);
                total+=bytes->size();auto secret=qxs::crypto::Secret::copy(qxs::encoding::bytes(*bytes));
                if(!secret)return std::unexpected(Status::config_error);
                c.material=std::make_shared<const qxs::crypto::Secret>(std::move(*secret));
            }
            return {};
        }catch(...){return std::unexpected(Status::overloaded);}
    }
    std::expected<Policy,Status> Policy::parse(std::string_view text){
        try {
            qxs::JsonLimits limits;limits.max_bytes=2U*1024U*1024U;
            auto root=qxs::parse_json(text,limits);require(root&&root->is_object());const auto& o=root->as_object();
            fields(o,{"accounts","account_refs","credentials","principals","local_group","remote","instance_id"});Policy p;
            if(o.contains("instance_id"))p.instance_id_=identifier(o,"instance_id");
            for(const auto& item:array(o,"accounts",4096)){
                const auto& a=item.as_object();fields(a,{"id","master","exchange","uid","profile","environment","additional_profiles"});
                Account v{identifier(a,"id"),identifier(a,"master"),identifier(a,"exchange"),identifier(a,"uid"),identifier(a,"profile"),env(get(a,"environment"))};
                if(const auto* profiles=a.if_contains("additional_profiles")){
                    require(profiles->is_array()&&profiles->as_array().size()<=32);
                    for(const auto& profile_item:profiles->as_array()){
                        const auto profile=str(profile_item);require(valid_identifier(profile)&&profile!=v.profile&&v.additional_profiles.insert(profile).second);
                    }
                }
                require(p.accounts_.accounts_.emplace(v.id,v).second);
            }
            for(const auto& [key,a]:p.accounts_.accounts_){const auto m=p.accounts_.accounts_.find(a.master);require(m!=p.accounts_.accounts_.end()&&m->second.master==m->second.id&&m->second.exchange==a.exchange&&m->second.environment==a.environment);(void)key;}
            // UID одного exchange/environment не может незаметно стать двумя
            // внутренними аккаунтами: иначе возможно разделение shared quota.
            std::set<std::tuple<std::string,Environment,std::string>> uids;
            for(const auto& [key,a]:p.accounts_.accounts_){(void)key;require(uids.emplace(a.exchange,a.environment,a.uid).second);}
            for(const auto& item:array(o,"account_refs",8192)){
                const auto& a=item.as_object();fields(a,{"ref","account"});auto id=identifier(a,"account");require(p.accounts_.accounts_.contains(id));require(p.accounts_.refs_.emplace(identifier(a,"ref"),id).second);
            }
            for(const auto& item:array(o,"credentials",8192)){
                const auto& a=item.as_object();fields(a,{"id","account","generation","file","effects","tax_only"});
                Credential c;c.id=identifier(a,"id");c.account=identifier(a,"account");c.generation=number(a.at("generation"),UINT64_MAX);c.file=absolute(get(a,"file"));
                require(c.generation>0&&p.accounts_.accounts_.contains(c.account));for(const auto& v:array(a,"effects",6))require(c.effects.insert(effect(str(v))).second);require(!c.effects.empty());
                if(const auto* tax=a.if_contains("tax_only")){require(tax->is_bool());c.tax_only=tax->as_bool();}
                if(c.tax_only)require(c.effects.size()==1U&&c.effects.contains(Effect::read)&&p.accounts_.accounts_.at(c.account).exchange=="bitget");
                require(p.credentials_.credentials_.emplace(c.id,c).second);
            }
            std::set<std::string> tokens,certificates;std::set<std::uint32_t> default_uids,token_uids;
            std::map<std::string,std::string,std::less<>> bybit_bot_owners;
            for(const auto& item:array(o,"principals",256)){
                const auto& a=item.as_object();fields(a,{"id","uid","token_sha256","certificate_sha256","admin","observe","grants"});
                Identity id;id.id=identifier(a,"id");id.token_hash=optional(a,"token_sha256");id.certificate=optional(a,"certificate_sha256");
                if(const auto* v=a.if_contains("uid"))id.uid=static_cast<std::uint32_t>(number(*v,UINT32_MAX-1));
                require(id.uid.has_value()!=!id.certificate.empty());
                if(!id.certificate.empty())require(hex(id.certificate)&&id.token_hash.empty()&&certificates.insert(id.certificate).second);
                if(!id.token_hash.empty()){require(id.uid&&hex(id.token_hash)&&tokens.insert(id.token_hash).second&&!default_uids.contains(*id.uid));token_uids.insert(*id.uid);}
                else if(id.uid)require(!token_uids.contains(*id.uid)&&default_uids.insert(*id.uid).second);
                if(const auto* v=a.if_contains("admin")){require(v->is_bool());id.admin=v->as_bool();}
                if(const auto* v=a.if_contains("observe"))id.observe=v->as_bool();
                for(const auto& g:array(a,"grants",4096)){
                    const auto& go=g.as_object();fields(go,{"operation","account_ref","credential","effect","transfer_pairs","target_uids","withdrawal_destinations","target_key_hashes","bybit_bot_ids"});
                    Grant v{identifier(go,"operation"),optional(go,"account_ref"),optional(go,"credential"),effect(get(go,"effect"))};
                    if(v.account_ref.empty())require(v.credential.empty()&&v.effect==Effect::read);
                    else{const auto ref=p.accounts_.refs_.find(v.account_ref);const auto cred=p.credentials_.credentials_.find(v.credential);require(ref!=p.accounts_.refs_.end()&&cred!=p.credentials_.credentials_.end()&&cred->second.account==ref->second&&cred->second.effects.contains(v.effect));}
                    const auto* bot_ids=go.if_contains("bybit_bot_ids");
                    if(v.operation=="bybit.v5.bot.futures-grid.get-detail"){
                        const auto* owner=p.accounts_.resolve(v.account_ref);
                        require(v.effect==Effect::read&&owner&&owner->id!=owner->master&&owner->exchange=="bybit"&&
                            owner->profile=="v5"&&owner->environment==Environment::live&&bot_ids&&bot_ids->is_array()&&
                            !bot_ids->as_array().empty()&&bot_ids->as_array().size()<=100U);
                        for(const auto& bot_value:bot_ids->as_array()){
                            const auto bot=str(bot_value);
                            require(!bot.empty()&&bot.size()<=20U&&bot.front()!='0'&&
                                std::ranges::all_of(bot,[](char c){return c>='0'&&c<='9';})&&v.bybit_bot_ids.emplace(bot).second);
                            const auto [binding,inserted]=bybit_bot_owners.emplace(bot,owner->id);
                            require(inserted||binding->second==owner->id);
                        }
                    }else require(!bot_ids);
                    if(const auto* pairs=go.if_contains("transfer_pairs")){
                        const bool old_transfer=v.operation=="bitget.uta.account.sub-transfer";
                        const bool move=v.operation=="bitget.uta.account.move-positions";
                        const bool sub_master=v.operation=="bitget.uta.account.sub-master-transfer";
                        const bool risk=v.operation=="bitget.uta.ins-loan.bind-uid";
                        require(!v.account_ref.empty()&&(((old_transfer||move||sub_master)&&v.effect==Effect::transfer)||(risk&&v.effect==Effect::admin)));
                        const auto* owner=p.accounts_.resolve(v.account_ref);
                        require(owner&&(risk||(sub_master?owner->id!=owner->master:owner->id==owner->master))&&owner->exchange=="bitget"&&owner->profile=="uta-v3"&&pairs->is_array()&&pairs->as_array().size()<=4096U&&!pairs->as_array().empty());
                        const auto valid_uid=[&](std::string_view uid){
                            return !uid.empty()&&uid.size()<=20U&&std::ranges::all_of(uid,[](char c){return c>='0'&&c<='9';})&&
                                std::ranges::any_of(p.accounts_.accounts_,[&](const auto& entry){const auto& candidate=entry.second;return candidate.uid==uid&&candidate.master==owner->master&&candidate.exchange==owner->exchange&&candidate.environment==owner->environment&&candidate.profile=="uta-v3";});
                        };
                        for(const auto& item_pair:pairs->as_array()){
                            const auto& pair=item_pair.as_object();fields(pair,{"from_uid","to_uid"});
                            auto from=get(pair,"from_uid"),to=get(pair,"to_uid");
                            require(valid_uid(from)&&valid_uid(to)&&(old_transfer?!(from==owner->uid&&to==owner->uid):from!=to));
                            if(sub_master){const auto* parent=p.accounts_.find(owner->master);require(parent&&from==owner->uid&&to==parent->uid);}
                            if(risk){
                                const auto* parent=p.accounts_.find(owner->master);require(parent&&to!=parent->uid);
                                if(owner->id!=owner->master)require(from==owner->uid);
                            }
                            require(v.transfer_pairs.emplace(std::move(from),std::move(to)).second);
                        }
                    }
                    if(const auto* targets=go.if_contains("target_uids")){
                        require((v.effect==Effect::admin||v.effect==Effect::credential)&&!v.account_ref.empty()&&
                            (v.operation=="bitget.uta.account.adjust-account-mode"||v.operation=="bitget.uta.user.delete-sub"||
                             v.operation=="bitget.uta.user.freeze-sub"||v.operation=="bitget.uta.account.add-groups-members"||
                             v.operation=="bitget.uta.account.remove-groups-members"||v.operation=="bitget.uta.user.set-rate-limit-quota"||
                             v.operation=="bitget.uta.broker.modify-sub"||v.operation=="bitget.uta.broker.modify-subaccount-email"||v.operation=="bitget.uta.broker.sub-deposit-address"||v.operation=="bitget.uta.account.sub-deposit-address"||
                             (v.effect==Effect::credential&&(v.operation=="bitget.uta.user.create-sub-api"||v.operation=="bitget.uta.user.create-custody-sub-api"||v.operation=="bitget.uta.broker.create-sub-apikey"||v.operation=="bitget.uta.broker.modify-sub-apikey"||v.operation=="bitget.uta.broker.delete-sub-apikey"||v.operation=="bitget.uta.broker.query-sub-apikey"))));
                        const auto* owner=p.accounts_.resolve(v.account_ref);
                        require(owner&&owner->id==owner->master&&owner->exchange=="bitget"&&owner->profile=="uta-v3"&&
                            targets->is_array()&&!targets->as_array().empty()&&targets->as_array().size()<=4096U);
                        for(const auto& item_uid:targets->as_array()){
                            const auto uid=str(item_uid);
                            require(uid!=owner->uid&&std::ranges::any_of(p.accounts_.accounts_,[&](const auto& entry){
                                const auto& child=entry.second;return child.uid==uid&&child.master==owner->id&&child.exchange==owner->exchange&&
                                    child.environment==owner->environment&&child.profile==owner->profile;})&&v.target_uids.emplace(uid).second);
                        }
                    }
                    if(const auto* keys=go.if_contains("target_key_hashes")){
                        require(v.effect==Effect::credential&&!v.account_ref.empty()&&
                            (v.operation=="bitget.uta.user.update-sub-api"||v.operation=="bitget.uta.user.delete-sub-api"||
                             v.operation=="bitget.uta.broker.modify-sub-apikey"||v.operation=="bitget.uta.broker.delete-sub-apikey"));
                        const auto* owner=p.accounts_.resolve(v.account_ref);require(owner&&owner->id==owner->master&&owner->exchange=="bitget"&&owner->profile=="uta-v3");
                        require(keys->is_array()&&!keys->as_array().empty()&&keys->as_array().size()<=4096U);
                        for(const auto& item_key:keys->as_array()){
                            const auto h=str(item_key);require(h.size()==64U&&std::ranges::all_of(h,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})&&v.target_key_hashes.emplace(h).second);
                        }
                    }
                    if(const auto* destinations=go.if_contains("withdrawal_destinations")){
                        const bool broker=v.operation=="bitget.uta.broker.sub-withdrawal";
                        require(v.effect==Effect::withdraw&&(broker||v.operation=="bitget.uta.account.withdrawal")&&!v.account_ref.empty());
                        const auto* owner=p.accounts_.resolve(v.account_ref);require(owner&&owner->exchange=="bitget"&&owner->profile=="uta-v3"&&
                            (!broker||owner->id==owner->master)&&destinations->is_array()&&!destinations->as_array().empty()&&destinations->as_array().size()<=4096U);
                        const auto safe=[](std::string_view value,std::size_t maximum){return value.size()<=maximum&&std::ranges::all_of(value,[](char c){return c>='!'&&c<='~';});};
                        for(const auto& destination_item:destinations->as_array()){
                            const auto& d=destination_item.as_object();fields(d,{"sub_uid","coin","method","chain","address","tag","inner_type","area_code"});
                            WithdrawalDestination target{optional(d,"sub_uid"),get(d,"coin"),get(d,"method"),optional(d,"chain"),get(d,"address"),optional(d,"tag"),optional(d,"inner_type"),optional(d,"area_code")};
                            require(!target.coin.empty()&&valid_identifier(target.coin,32U)&&!target.address.empty()&&safe(target.address,4096U)&&safe(target.tag,128U)&&safe(target.area_code,16U));
                            if(broker)require(!target.sub_uid.empty()&&target.sub_uid!=owner->uid&&std::ranges::any_of(p.accounts_.accounts_,[&](const auto& entry){const auto& child=entry.second;
                                return child.uid==target.sub_uid&&child.master==owner->id&&child.exchange==owner->exchange&&child.environment==owner->environment&&child.profile==owner->profile;}));
                            else require(target.sub_uid.empty());
                            if(target.method=="on_chain")require(valid_identifier(target.chain,64U)&&target.inner_type.empty()&&target.area_code.empty());
                            else{require(target.method=="internal_transfer"&&target.chain.empty()&&target.tag.empty()&&
                                (target.inner_type=="uid"||(!broker&&(target.inner_type=="email"||target.inner_type=="mobile")))&&
                                (target.inner_type=="mobile")==!target.area_code.empty());}
                            require(v.withdrawal_destinations.insert(std::move(target)).second);
                        }
                    }
                    // Никакого неявного wildcard для master key.
                    if(v.operation=="bitget.uta.account.sub-transfer")require(!v.transfer_pairs.empty());
                    require(std::none_of(id.grants.begin(),id.grants.end(),[&](const Grant& old){return old.operation==v.operation&&old.account_ref==v.account_ref&&old.effect==v.effect;}));id.grants.push_back(std::move(v));
                }
                require(p.principals_.emplace(id.id,id).second);
            }
            if(const auto* v=o.if_contains("local_group");v&&!v->is_null()){
                const auto& a=v->as_object();fields(a,{"gid","allowed_uids"});LocalGroup g;
                g.gid=static_cast<std::uint32_t>(number(a.at("gid"),UINT32_MAX-1));
                const auto& entries=array(a,"allowed_uids",1024);require(!entries.empty());
                std::set<std::uint32_t> unique;
                for(const auto& item:entries){
                    const auto uid=static_cast<std::uint32_t>(number(item,UINT32_MAX-1));
                    require(unique.insert(uid).second);
                }
                g.uids.assign(unique.begin(),unique.end());p.local_group_=std::move(g);
            }
            if(const auto* v=o.if_contains("remote");v&&!v->is_null()){
                const auto& a=v->as_object();fields(a,{"address","port","host","certificate","key","ca"});Remote r;
                r.address=get(a,"address");r.host=get(a,"host");r.port=static_cast<std::uint16_t>(number(a.at("port"),65535));
                r.certificate=absolute(get(a,"certificate")).string();r.key=absolute(get(a,"key")).string();r.ca=absolute(get(a,"ca")).string();
                require(!r.address.empty()&&!r.host.empty()&&r.port!=0&&r.host.size()<=255);p.remote_=std::move(r);
            }
            return p;
        } catch(const std::bad_alloc&){return std::unexpected(Status::overloaded);}catch(...){return std::unexpected(Status::config_error);}
    }
    const Identity* Policy::principal(std::string_view id)const{auto p=principals_.find(id);return p==principals_.end()?nullptr:&p->second;}
    const Identity* Policy::identify(std::optional<std::uint32_t> uid,std::string_view cert,std::string_view auth)const{
        std::string hash;if(!auth.empty()){
            if(!uid||!auth.starts_with("Bearer ")||auth.size()!=71)return nullptr;
            const auto token=auth.substr(7);if(!hex(token))return nullptr;
            auto h=digest(token);if(!h)return nullptr;hash=std::move(*h);
        }
        for(const auto& [key,p]:principals_){(void)key;if(uid){if(p.uid==uid&&equal_secret(p.token_hash,hash))return &p;}
            else if(!cert.empty()&&p.certificate==cert&&!p.uid)return &p;}
        return nullptr;
    }
    std::expected<Authorization,Status> Policy::authorize(std::string_view id,const OperationIdentity& op,std::string_view ref)const{
        const auto* p=principal(id);if(!p)return std::unexpected(Status::access_denied);
        for(const auto& g:p->grants){if(g.operation!=op.id||g.effect!=op.effect||g.account_ref!=ref)continue;
            if(op.access==Access::public_data&&op.effect==Effect::read&&ref.empty())return Authorization{nullptr,nullptr,&g};
            if(op.access!=Access::private_account||ref.empty())break;
            const auto* a=accounts_.resolve(ref);const auto* c=credentials_.find(g.credential);
            if(!a||!c||a->exchange!=op.exchange||(a->profile!=op.profile&&!a->additional_profiles.contains(op.profile))||a->environment!=op.environment||c->account!=a->id||!c->effects.contains(op.effect))break;
            // Операции с ключами разрешены только локальному администратору,
            // даже если другой principal получил ошибочный credential grant.
            if(op.exchange=="bitget"&&op.effect==Effect::credential&&(!p->admin||!p->uid))break;
            if(op.exchange=="bitget"&&((op.id=="bitget.uta.tax.records"&&!c->tax_only)||
                (c->tax_only&&op.id!="bitget.uta.tax.records"&&op.id!="bitget.uta.account.info")))break;
            return Authorization{a,c,&g,accounts_.find(a->master)};
        }
        return std::unexpected(Status::access_denied);
    }
    bool Policy::same_authentication(std::string_view id,const Policy& next)const{
        const auto* a=principal(id);const auto* b=next.principal(id);return a&&b&&a->uid==b->uid&&a->token_hash==b->token_hash&&a->certificate==b->certificate;
    }
    bool Policy::uses_private_or_write()const noexcept{
        if(!accounts_.accounts_.empty()||!credentials_.credentials_.empty())return true;
        for(const auto& [id,p]:principals_){
            (void)id;
            for(const auto& g:p.grants){
                if(!g.account_ref.empty()||!g.credential.empty())return true;
                if(g.effect!=Effect::unspecified&&g.effect!=Effect::read)return true;
            }
        }
        return false;
    }
    bool Policy::reload_compatible(const Policy& next)const{
        if(remote_!=next.remote_||local_group_!=next.local_group_||instance_id_!=next.instance_id_)return false;
        // Reload не повышает права. Новые grants/principals вводятся через
        // явный контролируемый restart, отзыв и rotation — через reload.
        for(const auto& [id,p]:next.principals_){
            const auto* old=principal(id);if(!old||p.uid!=old->uid||p.certificate!=old->certificate||(!old->admin&&p.admin))return false;
            if(p.observe&&!old->observe&&!old->admin)return false;
            if(!old->token_hash.empty()&&p.token_hash.empty())return false;
            if(!p.token_hash.empty()&&p.token_hash!=old->token_hash){
                for(const auto& [other_id,other]:principals_)
                    if(other_id!=id&&equal_secret(other.token_hash,p.token_hash))return false;
            }
            for(const auto& g:p.grants){
                const auto before=std::find_if(old->grants.begin(),old->grants.end(),[&](const Grant& entry){return entry.operation==g.operation&&entry.account_ref==g.account_ref&&entry.credential==g.credential&&entry.effect==g.effect;});
                if(before==old->grants.end()||!std::includes(before->transfer_pairs.begin(),before->transfer_pairs.end(),g.transfer_pairs.begin(),g.transfer_pairs.end())||!std::includes(before->target_uids.begin(),before->target_uids.end(),g.target_uids.begin(),g.target_uids.end())||
                    !std::includes(before->withdrawal_destinations.begin(),before->withdrawal_destinations.end(),g.withdrawal_destinations.begin(),g.withdrawal_destinations.end())||
                    !std::includes(before->target_key_hashes.begin(),before->target_key_hashes.end(),g.target_key_hashes.begin(),g.target_key_hashes.end())||
                    !std::includes(before->bybit_bot_ids.begin(),before->bybit_bot_ids.end(),g.bybit_bot_ids.begin(),g.bybit_bot_ids.end()))return false;
            }
        }
        // Нельзя перепривязать стабильный account/credential ID или alias.
        // Новые объекты также требуют restart: это не даёт удалить ID,
        // затем вернуть его с другим UID/alias или старой generation.
        for(const auto& [key,a]:next.accounts_.accounts_){(void)a;if(!accounts_.accounts_.contains(key))return false;}
        for(const auto& [key,a]:next.accounts_.refs_){(void)a;if(!accounts_.refs_.contains(key))return false;}
        for(const auto& [key,c]:next.credentials_.credentials_){(void)c;if(!credentials_.credentials_.contains(key))return false;}
        for(const auto& [key,a]:accounts_.accounts_)if(auto i=next.accounts_.accounts_.find(key);i!=next.accounts_.accounts_.end()&&!same_account(a,i->second))return false;
        for(const auto& [key,a]:accounts_.refs_)if(auto i=next.accounts_.refs_.find(key);i!=next.accounts_.refs_.end()&&a!=i->second)return false;
        for(const auto& [key,c]:credentials_.credentials_)if(auto i=next.credentials_.credentials_.find(key);i!=next.credentials_.credentials_.end()){
            const auto& n=i->second;if(c.account!=n.account||c.tax_only!=n.tax_only||n.generation<c.generation||(n.generation==c.generation&&n.file!=c.file)||!std::includes(c.effects.begin(),c.effects.end(),n.effects.begin(),n.effects.end()))return false;
            if(n.generation==c.generation&&c.material&&n.material&&!qxs::crypto::constant_time_equal(c.material->view(),n.material->view()))return false;
        }
        return true;
    }
    std::expected<qxs::crypto::Secret,Status> Policy::secret(const Credential& credential)const{
        return credentials_.copy(credential);
    }
    std::expected<qxs::crypto::Secret,Status> CredentialStore::copy(const Credential& credential)const{
        const auto* c=find(credential.id);if(!c||c->generation!=credential.generation||c->account!=credential.account||!c->material)return std::unexpected(Status::auth_failed);
        auto s=qxs::crypto::Secret::copy(c->material->view());if(!s)return std::unexpected(Status::auth_failed);return std::move(*s);
    }
    std::optional<std::string_view> raw_member(std::string_view json,std::string_view key){
        // Только структурные границы. Экранированный ключ декодируется
        // библиотекой; пробелы, escapes и числа значения не изменяются.
        std::size_t i=0;auto ws=[&]{while(i<json.size()&&(json[i]==' '||json[i]=='\n'||json[i]=='\r'||json[i]=='\t'))++i;};
        auto quoted=[&](){if(i>=json.size()||json[i++]!='"')return false;while(i<json.size()){const char ch=json[i++];if(ch=='"')return true;if(ch=='\\'){if(i==json.size())return false;++i;}}return false;};
        ws();if(i==json.size()||json[i++]!='{')return {};ws();
        while(i<json.size()&&json[i]!='}'){
            const auto start=i;if(!quoted())return {};auto k=qxs::parse_json(json.substr(start,i-start));if(!k||!k->is_string())return {};ws();if(i==json.size()||json[i++]!=':')return {};ws();const auto begin=i;
            std::size_t depth=0;while(i<json.size()){
                const char c=json[i];if(c=='"'){if(!quoted())return {};continue;}
                if(c=='{'||c=='[')++depth;else if(c=='}'||c==']'){if(!depth)break;--depth;}else if(c==','&&!depth)break;++i;
            }
            auto end=i;while(end>begin&&(json[end-1]==' '||json[end-1]=='\n'||json[end-1]=='\r'||json[end-1]=='\t'))--end;
            if(std::string_view(k->as_string())==key)return json.substr(begin,end-begin);
            if(i==json.size()||json[i]!=',')break;
            ++i;ws();
        }return {};
    }
}
