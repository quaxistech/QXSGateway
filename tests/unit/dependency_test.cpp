#include <qxs/version.hpp>
#include <qxs/runtime.hpp>
#include <iostream>

int main()
{
    // Проверяем реально скомпонованные QXS targets, а не наличие случайных
    // сторонних заголовков. Никакой сети или БД.
    if (qxs::version() != "0.2.0") return 1;
    auto rt = qxs::runtime::Runtime::create();
    if (!rt || !(*rt)->start()) return 1;
    const auto health = (*rt)->health().snapshot();
    if (!health || !health->live || !health->ready) return 1;
    if (!(*rt)->shutdown()) return 1;
    std::cout << "QXSLib 0.2.0 runtime linked and exercised\n";
}
