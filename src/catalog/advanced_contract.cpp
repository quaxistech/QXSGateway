#include "catalog/advanced_contract.hpp"
#include "catalog/protocol_contract.hpp"
#include <algorithm>
#include <new>
#include <set>

namespace quaxis::gateway::catalog
{
    namespace {
        using namespace std::chrono_literals;
        namespace bj=boost::json;
        std::string_view sv(const bj::string& s) noexcept {return {s.data(),s.size()};}
        const bj::value* field(const bj::value& v,const char* key) noexcept {
            return v.is_object()?v.as_object().if_contains(key):nullptr;
        }
        bool eq(const bj::value* v,std::string_view expected) noexcept {
            return v&&v->is_string()&&sv(v->as_string())==expected;
        }
        bool text_ok(std::string_view s,std::size_t max) noexcept {
            return !s.empty()&&s.size()<=max&&std::ranges::all_of(s,[](char c){return c>=' '&&c!='\x7f';});
        }
        bool source_ok(std::string_view s) noexcept {return text_ok(s,2048)&&s.starts_with("https://");}
        std::uint16_t le16(std::span<const std::byte> bytes,std::size_t i) noexcept {
            return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes[i]) |
                (std::to_integer<unsigned>(bytes[i+1])<<8U));
        }
        std::uint32_t le32(std::span<const std::byte> bytes) noexcept {
            return static_cast<std::uint32_t>(le16(bytes,0))|(static_cast<std::uint32_t>(le16(bytes,2))<<16U);
        }
        auto malformed() {return std::unexpected(AdvancedIssue::malformed);}
    }
    bool valid_advanced_profile(const ProtocolProfile& p) noexcept {
        if (p.sbe_frame) {
            const auto& r=*p.sbe_frame;
            if (p.protocol!=Protocol::websocket_stream||p.encoding!=FrameEncoding::json_sbe||
                !source_ok(r.source)||r.schema_file.size()>256||!r.schema_file.starts_with("schemas/sbe/")||
                !r.schema_file.ends_with(".xml")||r.schema_file.find("..")!=std::string::npos||
                !std::ranges::all_of(r.schema_file,[](char c){return (c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='.'||c=='/';})||
                r.schema_id==0||r.templates.empty()||r.templates.size()>128) return false;
            for (std::size_t i=0;i<r.templates.size();++i) {
                const auto& t=r.templates[i];
                if (!t.template_id||!t.root_bytes||t.group_entry_bytes.size()>16||
                    std::ranges::any_of(t.group_entry_bytes,[](auto n){return n==0;})) return false;
                for (std::size_t j=0;j<i;++j) if (r.templates[j].template_id==t.template_id) return false;
            }
        }
        if (p.fix_session) {
            const auto& r=*p.fix_session;
            if (p.protocol!=Protocol::fix||p.auth!=SessionAuth::fix_logon||!source_ok(r.source)||
                r.heartbeat_min<=0s||r.heartbeat_max<r.heartbeat_min||r.heartbeat_max>24h) return false;
            if (p.encoding==FrameEncoding::sbe ? r.begin_string.has_value() : r.begin_string!="FIX.4.4") return false;
            switch(r.role) {
            case FixRole::order_entry:case FixRole::drop_copy:case FixRole::market_data:break;
            default:return false;
            }
        }
        if (p.fix_sofh) {
            if (p.protocol!=Protocol::fix||!p.fix_session||
                (p.encoding!=FrameEncoding::sbe&&p.encoding!=FrameEncoding::fix_tag_value_sbe)||
                p.fix_sofh->encoding_type!=0xEB50U||p.fix_sofh->header_bytes!=20||!source_ok(p.fix_sofh->source)) return false;
        }
        return true;
    }
    std::expected<SbeInspection,AdvancedIssue> inspect_sbe_frame(const ProtocolProfile& p,
        std::span<const std::byte> bytes,std::size_t max_bytes) {
        if (!p.sbe_frame) return std::unexpected(AdvancedIssue::unsupported);
        if (!valid_advanced_profile(p)) return std::unexpected(AdvancedIssue::invalid_rule);
        if (!max_bytes||bytes.size()>max_bytes) return std::unexpected(AdvancedIssue::resource_limit);
        if (bytes.size()<8) return malformed();
        SbeInspection result{le16(bytes,0),le16(bytes,2),le16(bytes,4),le16(bytes,6),0,0};
        const auto& rule=*p.sbe_frame;
        if (result.schema_id!=rule.schema_id||result.version!=rule.version)
            return std::unexpected(AdvancedIssue::incompatible_schema);
        const auto t=std::ranges::find(rule.templates,result.template_id,&SbeTemplateRule::template_id);
        if (t==rule.templates.end()) return std::unexpected(AdvancedIssue::incompatible_schema);
        if (result.block_length!=t->root_bytes||result.block_length>bytes.size()-8) return malformed();
        std::size_t offset=8U+result.block_length;
        // Перед умножением проверяем остаток делением. Не выделяем память
        // по недоверенному count и не читаем за пределами frame.
        for (const auto block:t->group_entry_bytes) {
            if (bytes.size()-offset<4) return malformed();
            const auto entry=le16(bytes,offset),count=le16(bytes,offset+2);
            offset+=4;
            if (entry!=block||count>(bytes.size()-offset)/block) return malformed();
            offset+=static_cast<std::size_t>(count)*block;
        }
        if (offset==bytes.size()) return malformed();
        const auto length=std::to_integer<std::size_t>(bytes[offset++]);
        if (!length||length!=bytes.size()-offset) return malformed();
        result.symbol_offset=offset;result.symbol_bytes=length;
        return result;
    }
    std::expected<std::uint32_t,AdvancedIssue> fix_sbe_frame_length(const ProtocolProfile& p,
        std::span<const std::byte> bytes,std::size_t max_bytes) {
        if (!p.fix_sofh) return std::unexpected(AdvancedIssue::unsupported);
        if (!valid_advanced_profile(p)) return std::unexpected(AdvancedIssue::invalid_rule);
        if (bytes.size()<6) return malformed(); // менеджер сначала собирает 6 байт
        const auto length=le32(bytes);
        if (le16(bytes,4)!=p.fix_sofh->encoding_type||length<6U+p.fix_sofh->header_bytes) return malformed();
        if (length>max_bytes) return std::unexpected(AdvancedIssue::resource_limit);
        return length;
    }
    std::optional<McpEdition> mcp_edition(std::string_view version) noexcept {
        if (version=="2025-11-25"||version=="2025-03-26") return McpEdition{
            version=="2025-11-25"?"2025-11-25":"2025-03-26",McpLifecycle::initialized_session,false};
        if (version=="2026-07-28") return McpEdition{"2026-07-28",McpLifecycle::stateless_request,true};
        return std::nullopt;
    }
    McpFrame classify_mcp_response(std::string_view id,const bj::value& v) noexcept {
        if (!v.is_object()||!eq(field(v,"jsonrpc"),"2.0")||id.empty()) return McpFrame::malformed;
        const auto* received=field(v,"id");
        if (!received||!eq(received,id)) return McpFrame::unrelated;
        if (field(v,"method")) return McpFrame::malformed;
        const auto* result=field(v,"result");const auto* error=field(v,"error");
        if (static_cast<bool>(result)==static_cast<bool>(error)) return McpFrame::malformed;
        if (result) return result->is_object()?McpFrame::result:McpFrame::malformed;
        const auto* code=field(*error,"code");const auto* message=field(*error,"message");
        return code&&(code->is_int64()||code->is_uint64())&&message&&message->is_string()?McpFrame::error:McpFrame::malformed;
    }
    std::expected<McpToolPage,AdvancedIssue> inspect_mcp_tool_page(std::string_view id,const bj::value& v,std::size_t max_tools) {
        if (classify_mcp_response(id,v)!=McpFrame::result) return malformed();
        const auto* result=field(v,"result");const auto* tools=field(*result,"tools");
        if (!tools||!tools->is_array()) return malformed();
        if (!max_tools||max_tools>4096||tools->as_array().size()>max_tools) return std::unexpected(AdvancedIssue::resource_limit);
        try {
            McpToolPage out; std::set<std::string,std::less<>> unique;
            for (const auto& tool:tools->as_array()) {
                const auto* name=field(tool,"name");const auto* schema=field(tool,"inputSchema");
                if (!name||!name->is_string()||!text_ok(sv(name->as_string()),256)||
                    !schema||!schema->is_object()||!eq(field(*schema,"type"),"object")) return malformed();
                std::string value(sv(name->as_string()));
                if (!unique.insert(value).second) return malformed();
                out.names.push_back(std::move(value));
            }
            if (const auto* cursor=field(*result,"nextCursor")) {
                if (!cursor->is_string()||cursor->as_string().empty()) return malformed();
                if (cursor->as_string().size()>4096) return std::unexpected(AdvancedIssue::resource_limit);
                out.next_cursor=std::string(sv(cursor->as_string()));
            }
            return out;
        } catch (const std::bad_alloc&) {return std::unexpected(AdvancedIssue::memory_limit);}
    }
}
