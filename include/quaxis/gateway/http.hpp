#pragma once
// Build-tree API технического слоя. Приложения владельца используют daemon
// и SDK после этапа 6, не создают собственные connection pools per key.
#include "execution/http_engine.hpp"
#include "execution/qxs_http_transport.hpp"
