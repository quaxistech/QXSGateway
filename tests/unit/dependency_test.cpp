// ============================================================
// QXSGateway
//
// Проверка основных программных зависимостей.
//
// Тест не обращается к криптобиржам и не требует интернета.
// Его задача — проверить доступность и базовую
// работоспособность используемых библиотек.
// ============================================================


// Асинхронный сетевой ввод-вывод.
#include <boost/asio.hpp>

// Поддержка TLS в Boost.Asio.
#include <boost/asio/ssl.hpp>

// Реализация протокола WebSocket.
#include <boost/beast/websocket.hpp>

// Работа с форматом JSON.
#include <boost/json.hpp>

// HTTP/HTTPS-клиент.
#include <curl/curl.h>

// Библиотека SQLite.
#include <sqlite3.h>

// Стандартные библиотеки C++.
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>


int main()
{
    try
    {
        // ====================================================
        // 1. Проверка Boost.JSON.
        // ====================================================

        // Создаём JSON-объект из текстового представления.
        const auto value = boost::json::parse(
            R"({"ok":true})"
        );

        // Проверяем, что значение поля ok равно true.
        if (!value.as_object().at("ok").as_bool())
        {
            throw std::runtime_error(
                "Boost.JSON check failed"
            );
        }

        std::cout << "[OK] Boost.JSON\n";


        // ====================================================
        // 2. Проверка Boost.Asio.
        // ====================================================

        // io_context — основной исполнитель асинхронных
        // операций Boost.Asio.
        boost::asio::io_context io;

        // Переменная показывает, была ли выполнена
        // поставленная в очередь операция.
        bool executed = false;

        // Помещаем функцию в очередь исполнения io_context.
        boost::asio::post(
            io,
            [&executed]()
            {
                executed = true;
            }
        );

        // Запускаем обработку очереди событий.
        io.run();

        // Проверяем, была ли выполнена функция.
        if (!executed)
        {
            throw std::runtime_error(
                "Boost.Asio check failed"
            );
        }

        std::cout << "[OK] Boost.Asio\n";


        // ====================================================
        // 3. Проверка Boost.Beast WebSocket.
        // ====================================================

        // Создаём WebSocket-поток на основе TCP-сокета.
        //
        // На данном этапе соединение с внешним сервером
        // не устанавливаем.
        boost::beast::websocket::stream<
            boost::asio::ip::tcp::socket
        > websocket(io);

        // Только что созданное WebSocket-соединение
        // должно находиться в закрытом состоянии.
        if (websocket.is_open())
        {
            throw std::runtime_error(
                "Unexpected WebSocket state"
            );
        }

        std::cout << "[OK] Boost.Beast WebSocket\n";


        // ====================================================
        // 4. Проверка OpenSSL.
        // ====================================================

        // Создаём TLS-контекст клиентского соединения.
        boost::asio::ssl::context tls(
            boost::asio::ssl::context::tls_client
        );

        // Загружаем системное хранилище доверенных
        // сертификатов.
        tls.set_default_verify_paths();

        // Включаем проверку сертификатов удалённых серверов.
        tls.set_verify_mode(
            boost::asio::ssl::verify_peer
        );

        std::cout << "[OK] OpenSSL TLS context\n";


        // ====================================================
        // 5. Проверка libcurl Multi API.
        // ====================================================

        // Глобальная инициализация библиотеки libcurl.
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        {
            throw std::runtime_error(
                "libcurl initialization failed"
            );
        }

        // Создаём объект управления несколькими
        // HTTP-соединениями.
        const auto multi = curl_multi_init();

        // Запоминаем результат инициализации до освобождения
        // объекта.
        const bool multi_created = multi != nullptr;

        // Освобождаем объект, если он был создан.
        if (multi_created)
        {
            curl_multi_cleanup(multi);
        }

        // Освобождаем глобальные ресурсы libcurl.
        curl_global_cleanup();

        // Проверяем результат инициализации.
        if (!multi_created)
        {
            throw std::runtime_error(
                "libcurl Multi initialization failed"
            );
        }

        std::cout << "[OK] libcurl Multi API\n";


        // ====================================================
        // 6. Проверка SQLite.
        // ====================================================

        // Проверяем возможность вызова функции библиотеки
        // и получения числовой версии SQLite.
        if (sqlite3_libversion_number() <= 0)
        {
            throw std::runtime_error(
                "SQLite check failed"
            );
        }

        std::cout
            << "[OK] SQLite "
            << sqlite3_libversion()
            << '\n';


        // Все проверки завершились успешно.
        std::cout
            << '\n'
            << "All dependency checks passed.\n";

        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        // Если во время проверки возникло исключение,
        // выводим его текст и завершаем тест с ошибкой.
        std::cerr
            << "[ERROR] "
            << error.what()
            << '\n';

        return EXIT_FAILURE;
    }
}
