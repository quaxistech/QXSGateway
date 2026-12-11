#include "catalog/advanced_contract.hpp"
#include "exchanges/protocol_policy.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
    namespace cat=quaxis::gateway::catalog;
    namespace ex=quaxis::gateway::exchanges;
    namespace bj=boost::json;
    void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    void append16(std::vector<std::byte>& b,std::uint16_t v){b.push_back(static_cast<std::byte>(v&255U));b.push_back(static_cast<std::byte>(v>>8U));}
    // Синтетический framing fixture, не реальные рыночные значения.
    std::vector<std::byte> frame(const cat::SbeTemplateRule& t){
        std::vector<std::byte> b;append16(b,t.root_bytes);append16(b,t.template_id);append16(b,1);append16(b,5);
        b.resize(b.size()+t.root_bytes);
        for(auto block:t.group_entry_bytes){append16(b,block);append16(b,2);b.resize(b.size()+2U*block);}
        b.push_back(std::byte{3});b.push_back(std::byte{'B'});b.push_back(std::byte{'T'});b.push_back(std::byte{'C'});return b;
    }
    void verify(){
        const auto bg=ex::bitget_protocols();const auto& p=bg.profiles.at("uta-sbe");
        check(cat::valid_advanced_profile(p)&&p.sbe_frame.has_value(),"SBE policy");
        for(const auto& t:p.sbe_frame->templates){
            auto b=frame(t);auto result=cat::inspect_sbe_frame(p,b);
            check(result&&result->template_id==t.template_id&&result->symbol_offset==b.size()-3&&result->symbol_bytes==3,"SBE framing");
            check(!cat::inspect_sbe_frame(p,b,8),"frame budget");
            auto bad=b;bad[6]=std::byte{4};check(!cat::inspect_sbe_frame(p,bad),"old schema");
            bad=b;bad[2]=std::byte{0};bad[3]=std::byte{0};check(!cat::inspect_sbe_frame(p,bad),"unknown template");
            b.pop_back();check(!cat::inspect_sbe_frame(p,b),"truncation");
            if(!t.group_entry_bytes.empty()){bad=frame(t);bad[8U+t.root_bytes+2U]=std::byte{255};check(!cat::inspect_sbe_frame(p,bad),"group overrun");}
        }
        const auto bn=ex::binance_protocols();const auto& fix=bn.profiles.at("spot-fix-oe-sbe");
        check(cat::valid_advanced_profile(fix)&&fix.fix_session&&fix.fix_session->role==cat::FixRole::order_entry,"FIX session");
        std::vector<std::byte> sofh{std::byte{32},std::byte{0},std::byte{0},std::byte{0},std::byte{0x50},std::byte{0xEB}};
        check(cat::fix_sbe_frame_length(fix,sofh)==32U,"SOFH framing");
        check(!cat::fix_sbe_frame_length(fix,sofh,31),"SOFH budget");
        sofh[0]=std::byte{25};check(!cat::fix_sbe_frame_length(fix,sofh),"SOFH minimum");
        sofh[0]=std::byte{32};sofh[4]=std::byte{0};check(!cat::fix_sbe_frame_length(fix,sofh),"SOFH encoding");
        check(!cat::inspect_sbe_frame(fix,sofh),"different binary protocol");
        const auto by=ex::bybit_protocols();const auto& demo=by.profiles.at("spot-fix-oe-testnet");
        check(demo.environment==quaxis::gateway::Environment::demo&&demo.fix_session&&demo.fix_session->recovery==cat::FixRecovery::reset_without_resume,"demo FIX recovery");
        check(cat::mcp_edition("2025-11-25")->lifecycle==cat::McpLifecycle::initialized_session,"MCP initialized");
        check(cat::mcp_edition("2026-07-28")->request_metadata_required,"MCP stateless metadata");
        check(!cat::mcp_edition("unknown"),"unsupported MCP revision");
        auto v=bj::parse(R"({"jsonrpc":"2.0","id":"17","result":{"tools":[{"name":"example.read","inputSchema":{"type":"object"}}],"nextCursor":"next"}})");
        const auto page=cat::inspect_mcp_tool_page("17",v);check(page&&page->names.size()==1&&page->next_cursor=="next","MCP discovery page");
        check(cat::classify_mcp_response("18",v)==cat::McpFrame::unrelated,"MCP correlation");
        check(!cat::inspect_mcp_tool_page("17",v,0),"MCP budget");
        v.as_object().at("result").as_object().at("tools").as_array().push_back(bj::parse(R"({"name":"example.read","inputSchema":{"type":"object"}})"));
        check(!cat::inspect_mcp_tool_page("17",v),"duplicate tool");
        check(cat::classify_mcp_response("17",bj::parse(R"({"jsonrpc":"2.0","id":"17","error":{"code":-32601,"message":"missing"}})"))==cat::McpFrame::error,"MCP error");
        check(cat::classify_mcp_response("17",bj::parse(R"({"jsonrpc":"2.0","id":"17","result":{},"error":{}})"))==cat::McpFrame::malformed,"MCP ambiguous envelope");
    }
}
int main(){try{verify();std::cout<<"Advanced contract checks passed\n";return EXIT_SUCCESS;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
