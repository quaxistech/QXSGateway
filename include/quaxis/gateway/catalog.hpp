#pragma once

// Публичная точка входа для build-tree потребителя. Не сетевой SDK и не
// обещание стабильного ABI до завершения v1. Вызывающее приложение владеет
// MultiStore и удерживает immutable snapshot на время использования.
#include "catalog/registry.hpp"
#include "catalog/http_contract.hpp"
#include "catalog/advanced_contract.hpp"
#include "exchanges/registry.hpp"
