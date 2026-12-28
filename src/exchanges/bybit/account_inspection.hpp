#pragma once

#include "execution/http_engine.hpp"
#include <qxs/crypto.hpp>

namespace quaxis::gateway::bybit {
    struct ReadEvidence {
        std::string operation;
        Status status;
        unsigned http_status;
        std::string exchange_code;
        std::vector<std::string> incompatible_fields;
    };

    struct AccountScope {
        std::string_view uid;
        std::string_view parent_uid;
    };

    // Local provisioner only. The output contains identity and scoped permission flags.
    struct AccountEvidence {
        std::string uid;
        std::string parent_uid;
        bool read_only;
        bool orders;
        bool positions;
        bool submember_transfer;
        bool withdraw;
        std::vector<ReadEvidence> reads;
    };

    [[nodiscard]] std::expected<AccountEvidence,Status> inspect_subaccount(
        const catalog::MultiRevision&,execution::Transport&,qxs::crypto::ByteView,
        std::optional<AccountScope> approved_scope={});
}
