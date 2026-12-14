#pragma once

#include "catalog/protocol_contract.hpp"
#include <variant>

namespace quaxis::gateway::bitget {
    // Величины сохраняются как точная пара mantissa/exponent из wire.
    // Ни double, ни пересчёта цены/количества на стороне транспорта.
    struct SbeLevel {std::int64_t price,size;};
    struct SbeDepth50 {
        std::uint64_t timestamp_us,sequence,previous;
        bool snapshot;
        std::vector<SbeLevel> asks,bids;
    };
    struct SbeBbo {std::uint64_t timestamp_us,sequence;SbeLevel bid,ask;};
    struct SbeTrade {std::uint64_t timestamp_us,execution_id;SbeLevel level;bool sell,rpi;};
    struct SbeTrades {std::vector<SbeTrade> trades;};
    struct SbeMarketFrame {
        catalog::BinaryFrameInfo routing;
        std::uint64_t stream_timestamp_us;
        std::int8_t price_exponent,size_exponent;
        std::variant<SbeDepth50,SbeBbo,SbeTrades> data;
    };
    // routing.symbol — borrowed view на исходный immutable frame.
    // Вызывающий сохраняет bytes в течение использования результата.
    [[nodiscard]] std::expected<SbeMarketFrame,catalog::AdvancedIssue> decode_sbe(
        const catalog::ProtocolProfile&,std::span<const std::byte>,std::size_t max_bytes=8U*1024U*1024U);
    // Единственный адаптерный hook для общего WS engine. Проверяет полное
    // сообщение, но не заменяет RAW при отправке через IPC/SDK.
    [[nodiscard]] std::expected<catalog::BinaryFrameInfo,catalog::AdvancedIssue> route_sbe(
        const catalog::ProtocolProfile&,std::span<const std::byte>,std::size_t);
}
