#include "access/policy.hpp"
#include <iostream>
#include <unistd.h>
#include <boost/json.hpp>
using namespace quaxis::gateway;
namespace ac=quaxis::gateway::access;
namespace bj=boost::json;
int main(){
    int failures=0;auto check=[&](bool ok,const char* name){if(!ok){std::cerr<<name<<'\n';++failures;}};
    auto token=ac::digest(std::string(64,'a'));auto owner_token=ac::digest(std::string(64,'c'));if(!token||!owner_token)return 1;
    const auto uid=static_cast<std::uint32_t>(::geteuid());
    bj::object fixture{
        {"accounts",bj::array{bj::object{{"id","master"},{"master","master"},{"exchange","bitget"},{"uid","100"},{"profile","uta-v3"},{"environment","live"}},bj::object{{"id","sub"},{"master","master"},{"exchange","bitget"},{"uid","101"},{"profile","uta-v3"},{"environment","live"}}}},
        {"account_refs",bj::array{bj::object{{"ref","master-ref"},{"account","master"}},bj::object{{"ref","sub-ref"},{"account","sub"}}}},
        {"credentials",bj::array{bj::object{{"id","sub-key-1"},{"account","sub"},{"generation",1},{"file","/tmp/not-a-real-key-1"},{"effects",bj::array{"read","trade"}}},bj::object{{"id","sub-key-2"},{"account","sub"},{"generation",1},{"file","/tmp/not-a-real-key-2"},{"effects",bj::array{"read"}}},bj::object{{"id","main-key"},{"account","master"},{"generation",1},{"file","/tmp/not-a-real-main-key"},{"effects",bj::array{"read","trade"}}}}},
        {"principals",bj::array{bj::object{{"id","owner"},{"uid",uid},{"token_sha256",*owner_token},{"admin",true},{"grants",bj::array{bj::object{{"operation","bitget.uta.market.time"},{"effect","read"}}}}},bj::object{{"id","radar"},{"uid",uid},{"token_sha256",*token},{"grants",bj::array{bj::object{{"operation","bitget.uta.account.balance"},{"account_ref","sub-ref"},{"credential","sub-key-2"},{"effect","read"}},bj::object{{"operation","bitget.uta.trade.order"},{"account_ref","sub-ref"},{"credential","sub-key-1"},{"effect","trade"}}}}}}}
    };
    auto p=ac::Policy::parse(bj::serialize(fixture));if(!p){std::cerr<<"fixture rejected\n";return 1;}
    auto local=p->identify(uid,{},"Bearer "+std::string(64,'c'));check(!p->identify(uid,{},{}),"no tokenless fallback for shared UID");check(local&&local->id=="owner","local identity");
    auto radar=p->identify(uid,{},"Bearer "+std::string(64,'a'));check(radar&&radar->id=="radar","token identity");
    check(!p->identify(uid,{},"Bearer "+std::string(64,'b')),"wrong token must not fallback");check(!p->identify(uid==UINT32_MAX?uid-1:uid+1,{},{}),"other uid denied");
    OperationIdentity read{"bitget.uta.account.balance","bitget","uta-v3","r1",Environment::live,OperationKind::rest,Access::private_account,Effect::read,false};
    auto granted=p->authorize("radar",read,"sub-ref");check(granted&&granted->account->uid=="101"&&granted->credential->id=="sub-key-2","read selects configured key");
    check(!p->authorize("radar",read,"master-ref"),"cross-account denial");check(!p->authorize("owner",read,"sub-ref"),"admin does not imply account read");
    read.environment=Environment::demo;check(!p->authorize("radar",read,"sub-ref"),"demo/live isolation");read.environment=Environment::live;
    read.id="bitget.uta.trade.order";read.effect=Effect::write;auto trade=p->authorize("radar",read,"sub-ref");check(trade&&trade->credential->id=="sub-key-1","trade key separate");
    read.effect=Effect::withdraw;check(!p->authorize("radar",read,"sub-ref"),"withdraw not implied by trade");
    auto changed=fixture;changed.at("credentials").as_array()[0].as_object()["generation"]=2;auto rotated=ac::Policy::parse(bj::serialize(changed));check(rotated&&p->reload_compatible(*rotated),"rotation supported");if(rotated)check(!rotated->reload_compatible(*p),"rollback generation denied");
    changed=fixture;changed.at("principals").as_array()[1].as_object()["admin"]=true;auto expanded=ac::Policy::parse(bj::serialize(changed));check(expanded&&!p->reload_compatible(*expanded),"admin escalation denied");
    changed=fixture;changed.at("principals").as_array()[1].as_object()["grants"]=bj::array{};auto revoked=ac::Policy::parse(bj::serialize(changed));check(revoked&&p->reload_compatible(*revoked)&&!revoked->authorize("radar",read,"sub-ref"),"revoke");
    changed=fixture;changed.at("credentials").as_array().pop_back();auto removed=ac::Policy::parse(bj::serialize(changed));
    check(removed&&p->reload_compatible(*removed)&&!removed->reload_compatible(*p),"deleted credential cannot be reintroduced by reload");
    changed=fixture;changed.at("account_refs").as_array()[1].as_object()["account"]="master";check(!ac::Policy::parse(bj::serialize(changed)),"invalid alias/credential");
    changed=fixture;changed.at("accounts").as_array()[1].as_object()["uid"]="100";check(!ac::Policy::parse(bj::serialize(changed)),"duplicated external account");
    changed=fixture;changed.at("credentials").as_array()[0].as_object()["file"]="relative";check(!ac::Policy::parse(bj::serialize(changed)),"relative secret rejected");
    check(!ac::Policy::parse(R"({"accounts":[],"accounts":[],"account_refs":[],"credentials":[],"principals":[]})"),"duplicate JSON keys rejected");
    auto raw=ac::raw_member(R"({"request_id":"x\"}","\u0070arams": { "amount": 0.000000000000000001, "array":[{"x":"}\""}] }, "operation":"op"})","params");
    check(raw&&*raw==R"({ "amount": 0.000000000000000001, "array":[{"x":"}\""}] })","exact raw lexical extraction");
    changed=fixture;
    changed["local_group"]=bj::object{{"gid",static_cast<std::uint32_t>(::getegid())},{"allowed_uids",bj::array{uid}}};
    auto group=ac::Policy::parse(bj::serialize(changed));
    check(group&&group->local_group()&&group->local_group()->uids==std::vector<std::uint32_t>{uid},"explicit group allowlist");
    check(group&&!p->reload_compatible(*group)&&!group->reload_compatible(*p),"listener identity immutable on reload");
    changed.at("local_group").as_object()["allowed_uids"]=bj::array{uid,uid};
    check(!ac::Policy::parse(bj::serialize(changed)),"duplicate group UID denied");
    changed.at("local_group").as_object()["allowed_uids"]=bj::array{};
    check(!ac::Policy::parse(bj::serialize(changed)),"empty group UID allowlist denied");
    return failures?1:0;
}
