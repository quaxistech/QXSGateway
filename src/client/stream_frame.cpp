#include "stream_worker.hpp"
#include "core/stream_wire.hpp"
#include <qxs/json.hpp>

namespace quaxis::gateway::client::detail {
    std::expected<StreamFrame,Failure> split_frame(std::string bytes,bool binary,std::size_t max_bytes) {
        const auto invalid=[] { return std::unexpected(Failure{FailureKind::protocol}); };
        if(bytes.empty()||bytes.size()>max_bytes)return invalid();
        if(!binary)return StreamFrame{std::move(bytes),{},false};
        auto decoded=stream_wire::decode(std::move(bytes),max_bytes);
        if(!decoded)return std::unexpected(Failure{decoded.error()==stream_wire::Error::capacity?
            FailureKind::overloaded:FailureKind::protocol});
        // Даже синхронный Stream обязан отклонять malformed metadata.
        // AsyncStream дополнительно сопоставляет subscription/epoch/sequence.
        qxs::JsonLimits limits;limits.max_bytes=stream_wire::max_metadata_bytes;
        limits.max_depth=8;limits.max_nodes=128;
        auto metadata=qxs::parse_json(decoded->metadata,limits);
        if(!metadata||!metadata->is_object())return invalid();
        const auto& obj=metadata->as_object();
        const auto* type=obj.if_contains("type");const auto* format=obj.if_contains("format");
        if(!type||!type->is_string()||type->as_string()!="data"||
            !format||!format->is_string()||format->as_string()!="binary"||obj.if_contains("payload"))return invalid();
        return StreamFrame{std::move(decoded->metadata),std::move(decoded->payload),true};
    }
}
