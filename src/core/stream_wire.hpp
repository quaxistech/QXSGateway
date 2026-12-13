#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace quaxis::gateway::stream_wire {
    // Формат Gateway IPC v1: BE uint32 длина JSON, затем JSON и RAW bytes.
    // Не является биржевым протоколом. Нет преобразования binary payload.
    inline constexpr std::size_t header_bytes = 4;
    inline constexpr std::size_t max_metadata_bytes = 65536;
    enum class Error { invalid, capacity };
    struct Frame { std::string metadata, payload; };

    // Проверяем все размеры до allocation, включая сложение без overflow.
    [[nodiscard]] inline std::expected<std::string, Error> encode(
        std::string_view metadata, std::string_view payload, std::size_t limit) {
        if (metadata.empty() || metadata.size() > max_metadata_bytes ||
            payload.empty() || limit < header_bytes ||
            metadata.size() > limit - header_bytes ||
            payload.size() > limit - header_bytes - metadata.size())
            return std::unexpected(Error::invalid);
        try {
            std::string out;
            out.reserve(header_bytes + metadata.size() + payload.size());
            const auto n = static_cast<std::uint32_t>(metadata.size());
            for (const unsigned shift : {24U, 16U, 8U, 0U})
                out.push_back(static_cast<char>(static_cast<unsigned char>((n >> shift) & 0xffU)));
            out.append(metadata);
            out.append(payload);
            return out;
        } catch (...) {
            return std::unexpected(Error::capacity);
        }
    }

    [[nodiscard]] inline std::expected<Frame, Error> decode(std::string bytes, std::size_t limit) {
        if (bytes.size() > limit || bytes.size() < header_bytes)
            return std::unexpected(Error::invalid);
        std::uint32_t n = 0;
        for (std::size_t i = 0; i < header_bytes; ++i)
            n = (n << 8U) | static_cast<unsigned char>(bytes[i]);
        if (n == 0 || n > max_metadata_bytes || n >= bytes.size() - header_bytes)
            return std::unexpected(Error::invalid);
        try {
            auto metadata = bytes.substr(header_bytes, n);
            bytes.erase(0, header_bytes + static_cast<std::size_t>(n));
            return Frame{std::move(metadata), std::move(bytes)};
        } catch (...) {
            return std::unexpected(Error::capacity);
        }
    }
}
