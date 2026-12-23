#include "uzasset/server.hpp"
#include "uzasset/jobs.hpp"
#include "uzasset/operations.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace uzasset {
namespace {
using Json = nlohmann::json;
constexpr std::size_t body_limit = 64 * 1024;

void respond(httplib::Response& response, int status, const Json& body) {
    response.status = status;
    response.set_content(body.dump(), "application/json");
}

void reject(httplib::Response& response, int status, std::string_view code) {
    respond(response, status, {{"error", {{"code", code}}}});
    response.set_header("Connection", "close");
}

bool token_matches(std::string_view supplied, std::string_view expected) {
    if (supplied.size() != expected.size()) return false;
    unsigned char difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i)
        difference |= static_cast<unsigned char>(supplied[i]) ^ static_cast<unsigned char>(expected[i]);
    return difference == 0;
}

template<class Work> void invoke(httplib::Response& response, int success, Work&& work) {
    try {
        respond(response, success, work());
    } catch (const ServiceError& error) {
        reject(response, error.status >= 400 && error.status <= 599 ? error.status : 500, error.code);
    } catch (const Json::exception&) {
        reject(response, 400, "invalid_request");
    } catch (...) {
        reject(response, 500, "internal_error");
    }
}
}

void run_http_server(JobService& service, std::uint16_t port, const std::string& token,
                     const std::atomic_bool* stop) {
    if (!port) throw std::invalid_argument("HTTP port must be in 1..65535");
    if (token.size() < 32 || token.size() > 512 ||
        !std::all_of(token.begin(), token.end(), [](unsigned char c) { return c >= 33 && c <= 126; }))
        throw std::invalid_argument("UZASSET_TOKEN must contain 32..512 printable non-space ASCII characters");

    httplib::Server server;
    server.set_socket_options([](socket_t socket) {
        const int enabled = 1;
        if (::setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                         reinterpret_cast<const char*>(&enabled), sizeof(enabled)) != 0)
            throw std::runtime_error("Cannot configure exclusive HTTP socket");
    });
    server.new_task_queue = [] { return new httplib::ThreadPool(4, 32); };
    server.set_payload_max_length(body_limit);
    server.set_read_timeout(5);
    server.set_write_timeout(5);
    server.set_keep_alive_max_count(10);
    server.set_keep_alive_timeout(2);
    server.set_default_headers({{"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}});
    const std::string numeric_host = "127.0.0.1:" + std::to_string(port);
    const std::string named_host = "localhost:" + std::to_string(port);
    const std::string authorization = "Bearer " + token;

    // Runs before request-body loading; denied requests cannot reach a job handler.
    auto gate = [&](const httplib::Request& request, httplib::Response& response) {
        using Result = httplib::Server::HandlerResponse;
        if (request.has_header("Origin")) {
            reject(response, 403, "origin_not_allowed");
            return Result::Handled;
        }
        const std::string host = request.get_header_value("Host");
        if (request.get_header_value_count("Host") != 1 || (host != numeric_host && host != named_host)) {
            reject(response, 403, "host_not_allowed");
            return Result::Handled;
        }
        if (request.get_header_value_count("Authorization") != 1 ||
            !token_matches(request.get_header_value("Authorization"), authorization)) {
            reject(response, 401, "unauthorized");
            response.set_header("WWW-Authenticate", "Bearer");
            return Result::Handled;
        }
        if (request.target.find('?') != std::string::npos) {
            reject(response, 400, "query_parameters_not_supported");
            return Result::Handled;
        }
        if (request.has_header("Content-Encoding")) {
            reject(response, 415, "content_encoding_not_supported");
            return Result::Handled;
        }
        if (request.method == "POST" && request.path == "/v1/jobs") {
            const auto type = request.get_header_value("Content-Type");
            if (request.get_header_value_count("Content-Type") != 1 ||
                (type != "application/json" && type != "application/json; charset=utf-8")) {
                reject(response, 415, "json_content_type_required");
                return Result::Handled;
            }
        }
        return Result::Unhandled;
    };
    server.set_pre_routing_handler(gate);
    server.set_expect_100_continue_handler([&](const httplib::Request& request, httplib::Response& response) {
        return gate(request, response) == httplib::Server::HandlerResponse::Handled ? response.status : 100;
    });
    server.set_error_handler([](const httplib::Request&, httplib::Response& response) {
        if (response.body.empty()) reject(response, response.status, "http_request_failed");
    });
    server.set_exception_handler([](const httplib::Request&, httplib::Response& response, std::exception_ptr) {
        reject(response, 500, "internal_error");
    });
    server.Get("/health", [](const httplib::Request&, httplib::Response& response) {
        respond(response, 200, {{"status", "ok"}});
    });
    server.Get("/v1/capabilities", [](const httplib::Request&, httplib::Response& response) {
        Json names = Json::array();
        for (const auto& operation : ops::registry()) names.push_back(operation.name);
        respond(response, 200, {{"schema_version", 1}, {"operations", std::move(names)},
                               {"jobs", true}, {"cancellation", true}, {"report", true},
                               {"transport", "http-loopback"}, {"max_request_bytes", body_limit}});
    });
    server.Get("/v1/contracts", [&](const httplib::Request&, httplib::Response& response) {
        respond(response, 200, service.contracts());
    });
    server.Get("/v1/operations", [](const httplib::Request&, httplib::Response& response) {
        respond(response, 200, {{"schema_version", 1}, {"operations", ops::registry_json()}});
    });
    server.Post("/v1/jobs", [&](const httplib::Request& request, httplib::Response& response) {
        invoke(response, 202, [&] {
            auto input = Json::parse(request.body, [](int depth, Json::parse_event_t, Json&) {
                if (depth > 32) throw ServiceError(400, "json_depth_limit", "JSON nesting exceeds limit");
                return true;
            });
            if (!input.is_object()) throw ServiceError(400, "invalid_request", "Expected JSON object");
            return service.submit(input);
        });
    });
    server.Get("/v1/jobs", [&](const httplib::Request&, httplib::Response& response) {
        invoke(response, 200, [&] { return service.list(); });
    });
    server.Get(R"(/v1/jobs/([A-Za-z0-9_-]{1,128}))", [&](const httplib::Request& request, httplib::Response& response) {
        invoke(response, 200, [&] { return service.get(request.matches[1].str()); });
    });
    server.Post(R"(/v1/jobs/([A-Za-z0-9_-]{1,128})/cancel)",
                [&](const httplib::Request& request, httplib::Response& response) {
        if (!request.body.empty()) { reject(response, 400, "cancel_body_not_supported"); return; }
        invoke(response, 200, [&] { return service.cancel(request.matches[1].str()); });
    });
    server.Get(R"(/v1/jobs/([A-Za-z0-9_-]{1,128})/report)",
               [&](const httplib::Request& request, httplib::Response& response) {
        invoke(response, 200, [&] { return service.report(request.matches[1].str()); });
    });

    if (!server.bind_to_port("127.0.0.1", port)) throw std::runtime_error("Cannot bind loopback HTTP port");
    std::jthread watcher([&](std::stop_token lifetime) {
        while (!lifetime.stop_requested()) {
            if (stop && stop->load() && server.is_running()) { server.stop(); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
    if (!server.listen_after_bind()) throw std::runtime_error("Loopback HTTP listener failed");
}
}
