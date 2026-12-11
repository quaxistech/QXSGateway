#pragma once
#include "catalog/protocol_contract.hpp"

namespace quaxis::gateway::exchanges
{
    // Только статические доверенные определения. Новая биржа регистрирует
    // собственные профили и wire rules, а не изменяет общий парсер.
    [[nodiscard]] catalog::ProtocolTrust bitget_protocols();
    [[nodiscard]] catalog::ProtocolTrust binance_protocols();
    [[nodiscard]] catalog::ProtocolTrust bingx_protocols();
    [[nodiscard]] catalog::ProtocolTrust bybit_protocols();
    [[nodiscard]] catalog::ProtocolTrust gate_protocols();
}
