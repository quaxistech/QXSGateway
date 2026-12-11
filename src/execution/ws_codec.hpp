#pragma once
#include <expected>
#include <string>
#include <string_view>
#include <cstddef>

namespace quaxis::gateway::execution {
    enum class DecodeIssue { malformed, limit, memory };
    // Один gzip member, без trailing bytes; проверяются CRC и размер.
    // Не используем ISIZE из недоверенного trailer для allocation.
    [[nodiscard]] std::expected<std::string,DecodeIssue> gunzip_message(
        std::string_view input,std::size_t maximum);
}
