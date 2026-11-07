#pragma once

#include "core/dispatch.h"
#include "routes.h"
#include "token_store.h"

#include <simdjson.h>

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cpr {
class Session;
}

namespace slidal::tidal {

struct Error {
    long status{0};
    std::string code;
    std::string message;
};

enum class http_method { get, post, patch, del };

using Params = std::vector<std::pair<std::string, std::string>>;

class TidalClient {
public:
    TidalClient(TokenStore &tokens, Dispatcher dispatch);
    ~TidalClient();

    TidalClient(const TidalClient &) = delete;
    TidalClient &operator=(const TidalClient &) = delete;

    void authenticate(std::function<void(bool, std::string)> on_done);

    template<class T, class Parse>
    void get_json(Route route, Params params, Parse parse, std::function<void(T)> on_ok,
                  std::function<void(Error)> on_err);

    template<class T, class Parse>
    void mutate_json(http_method method, Route route, Params params, std::string body, Parse parse,
                     std::function<void(T)> on_ok, std::function<void(Error)> on_err)
    {
        const std::string idempotency_key = generate_uuid();
        submit([this, method, route, params = std::move(params), body = std::move(body),
                idempotency_key, parse = std::move(parse), on_ok = std::move(on_ok),
                on_err = std::move(on_err)](cpr::Session &session) mutable
        {
            Fetched fetched = fetch(session, route, params, route.authenticated, method, body,
                                    idempotency_key);
            if (fetched.status / 100 != 2) {
                Error error = make_error(fetched);
                post([on_err, error] { on_err(error); });
                return;
            }

            simdjson::dom::parser parser;
            simdjson::dom::element root;
            if (parser.parse(fetched.body).get(root) != simdjson::SUCCESS) {
                post([on_err] { on_err(Error{0, "parse", "Invalid response"}); });
                return;
            }

            auto value = parse(root);
            if (!value) {
                post([on_err] { on_err(Error{0, "parse", "Unexpected response shape"}); });
                return;
            }

            post([on_ok, value = std::move(*value)]() mutable { on_ok(std::move(value)); });
        });
    }

    void get_raw(Route route, Params params, std::function<void(std::string)> on_ok,
                 std::function<void(Error)> on_err);

    void upload_raw(std::string url, std::string method, std::string content_type,
                    std::vector<std::pair<std::string, std::string>> headers,
                    std::shared_ptr<const std::string> body, std::function<void()> on_ok,
                    std::function<void(Error)> on_err);

private:
    struct Fetched {
        long status{0};
        std::string body;
        std::string transport_error;
    };

    [[nodiscard]] Fetched fetch(cpr::Session &session, const Route &route, const Params &params,
                                bool authenticated, http_method method = http_method::get,
                                const std::string &body = {},
                                const std::string &idempotency_key = {});
    [[nodiscard]] static Error make_error(const Fetched &fetched);
    void submit(std::function<void(cpr::Session &)> task);
    void run();
    void post(std::function<void()> fn);

    TokenStore &tokens_;
    Dispatcher dispatch_;
    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void(cpr::Session &)>> tasks_;
    bool stopped_{false};
};

template<class T, class Parse>
void TidalClient::get_json(Route route, Params params, Parse parse, std::function<void(T)> on_ok,
                           std::function<void(Error)> on_err)
{
    submit(
        [this, route, params = std::move(params), parse = std::move(parse),
         on_ok = std::move(on_ok), on_err = std::move(on_err)](cpr::Session &session) mutable
        {
            Fetched fetched = fetch(session, route, params, route.authenticated);
            if (fetched.status != 200) {
                Error error = make_error(fetched);
                post([on_err, error] { on_err(error); });
                return;
            }

            simdjson::dom::parser parser;
            simdjson::dom::element root;
            if (parser.parse(fetched.body).get(root) != simdjson::SUCCESS) {
                post([on_err] { on_err(Error{0, "parse", "Invalid response"}); });
                return;
            }

            auto value = parse(root);
            if (!value) {
                post([on_err] { on_err(Error{0, "parse", "Unexpected response shape"}); });
                return;
            }

            post([on_ok, value = std::move(*value)]() mutable { on_ok(std::move(value)); });
        });
}

} // namespace slidal::tidal
