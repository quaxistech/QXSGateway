#include "exchanges/bitget/sbe.hpp"
#include <array>
#include <bit>
#include <new>

namespace quaxis::gateway::bitget {
    namespace {
        namespace cat=catalog;
        using Bytes=std::span<const std::byte>;
        constexpr std::array<std::string_view,4> categories{"spot","usdt-futures","coin-futures","usdc-futures"};
        std::uint8_t u8(Bytes b,std::size_t i) noexcept {return std::to_integer<std::uint8_t>(b[i]);}
        std::uint16_t u16(Bytes b,std::size_t i) noexcept {
            return static_cast<std::uint16_t>(static_cast<unsigned>(u8(b,i))|(static_cast<unsigned>(u8(b,i+1))<<8U));
        }
        std::uint64_t u64(Bytes b,std::size_t i) noexcept {
            std::uint64_t n=0;for(unsigned j=0;j<8;++j)n|=static_cast<std::uint64_t>(u8(b,i+j))<<(8U*j);return n;
        }
        std::int64_t i64(Bytes b,std::size_t i) noexcept {return std::bit_cast<std::int64_t>(u64(b,i));}
        std::int8_t i8(Bytes b,std::size_t i) noexcept {return std::bit_cast<std::int8_t>(u8(b,i));}
        SbeLevel level(Bytes b,std::size_t i) noexcept {return {i64(b,i),i64(b,i+8)};}
        bool valid_level(const SbeLevel& v,bool allow_empty) noexcept {
            return v.price>0?v.size>=0:allow_empty&&v.price==0&&v.size==0;
        }
        auto malformed(){return std::unexpected(cat::AdvancedIssue::malformed);}
    }
    std::expected<SbeMarketFrame,catalog::AdvancedIssue> decode_sbe(
        const catalog::ProtocolProfile& profile,std::span<const std::byte> bytes,std::size_t max_bytes) {
        try {
            const auto framing=cat::inspect_sbe_frame(profile,bytes,max_bytes);
            if(!framing)return std::unexpected(framing.error());
            // Сначала общий framing проверяет ВСЕ bounds. Дополнительно
            // фиксируем конкретную редакцию адаптера, а не произвольный XML.
            if(framing->schema_id!=1||framing->version!=5)return std::unexpected(cat::AdvancedIssue::incompatible_schema);
            SbeMarketFrame result{};
            const auto root=bytes.subspan(8,framing->block_length);
            result.routing.symbol={reinterpret_cast<const char*>(bytes.data()+framing->symbol_offset),framing->symbol_bytes};
            std::uint8_t category=0;
            if(framing->template_id==1001&&root.size()==40) {
                auto depth=SbeDepth50{u64(root,0),u64(root,8),u64(root,27),u8(root,35)==0,{}, {}};
                if(u8(root,35)>1||(depth.snapshot?depth.previous!=0:depth.previous>=depth.sequence))return malformed();
                result.price_exponent=i8(root,16);result.size_exponent=i8(root,17);
                result.stream_timestamp_us=u64(root,18);category=u8(root,26);
                std::size_t at=48;
                for(auto* levels:{&depth.asks,&depth.bids}) {
                    if(framing->symbol_offset-1<at||framing->symbol_offset-1-at<4)return malformed();
                    const auto block=u16(bytes,at),count=u16(bytes,at+2);at+=4;
                    // XML не задаёт максимум уровней в group; live-дельты
                    // Depth50 приходят и с >50 уровнями на сторону. Границей
                    // служит только фактический остаток кадра.
                    if(block!=16||count>(framing->symbol_offset-1-at)/16)return malformed();
                    levels->reserve(count);
                    for(std::uint16_t i=0;i<count;++i,at+=16) {
                        auto item=level(bytes,at);
                        if(!valid_level(item,depth.snapshot))return malformed();
                        levels->push_back(item);
                    }
                }
                if(at!=framing->symbol_offset-1)return malformed();
                result.routing.topic="books50";result.routing.kind=depth.snapshot?cat::BinaryData::snapshot:cat::BinaryData::delta;
                result.routing.sequence=depth.sequence;result.routing.previous=depth.previous;
                result.data=std::move(depth);
            }else if(framing->template_id==1002&&root.size()==64) {
                if(framing->symbol_offset!=73)return malformed();
                SbeBbo bbo{u64(root,0),u64(root,42),level(root,8),level(root,24)};
                if(!valid_level(bbo.bid,true)||!valid_level(bbo.ask,true))return malformed();
                result.price_exponent=i8(root,40);result.size_exponent=i8(root,41);
                result.stream_timestamp_us=u64(root,50);category=u8(root,58);
                result.routing.topic="books1";result.routing.kind=cat::BinaryData::snapshot;result.routing.sequence=bbo.sequence;
                result.data=bbo;
            }else if(framing->template_id==1003&&root.size()==16) {
                result.price_exponent=i8(root,0);result.size_exponent=i8(root,1);result.stream_timestamp_us=u64(root,2);category=u8(root,10);
                if(framing->symbol_offset<29)return malformed();
                const auto block=u16(bytes,24),count=u16(bytes,26);
                if(block!=40||!count||static_cast<std::size_t>(count)*40!=framing->symbol_offset-29)return malformed();
                SbeTrades batch;batch.trades.reserve(count);
                std::size_t at=28;
                for(std::uint16_t i=0;i<count;++i,at+=40) {
                    const auto side=u8(bytes,at+32),rpi=u8(bytes,at+33);const auto value=level(bytes,at+16);
                    if(side>1||rpi>1||value.price<=0||value.size<=0)return malformed();
                    batch.trades.push_back({u64(bytes,at),u64(bytes,at+8),value,side==1,rpi==1});
                }
                result.routing.topic="publicTrade";result.routing.kind=cat::BinaryData::event;
                result.data=std::move(batch);
            }else return std::unexpected(cat::AdvancedIssue::incompatible_schema);
            if(category>=categories.size())return malformed();
            result.routing.instrument_type=categories[category];
            if(!cat::bitget_ws_symbol(result.routing.symbol,result.routing.instrument_type))return malformed();
            return result;
        }catch(const std::bad_alloc&){return std::unexpected(cat::AdvancedIssue::memory_limit);}
    }
    std::expected<catalog::BinaryFrameInfo,catalog::AdvancedIssue> route_sbe(
        const catalog::ProtocolProfile& profile,std::span<const std::byte> bytes,std::size_t max_bytes){
        auto frame=decode_sbe(profile,bytes,max_bytes);if(!frame)return std::unexpected(frame.error());return frame->routing;
    }
}
