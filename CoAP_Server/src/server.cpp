#include "coap_server/server.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <netdb.h>
#include <optional>
#include <sstream>

namespace coap_sensor {
namespace {

std::string peer_string(coap_session_t* session) {
    const coap_address_t* remote = coap_session_get_addr_remote(session);
    if (remote != nullptr) {
        unsigned char buffer[128];
        const std::size_t length =
            coap_print_addr(remote, buffer, sizeof(buffer));
        if (length > 0) {
            return std::string(reinterpret_cast<const char*>(buffer), length);
        }
    }
    const char* peer = coap_session_str(session);
    return peer != nullptr ? std::string(peer) : std::string("unknown");
}

std::string pdu_type_string(coap_pdu_type_t type) {
    switch (type) {
        case COAP_MESSAGE_CON:
            return "CON";
        case COAP_MESSAGE_NON:
            return "NON";
        case COAP_MESSAGE_ACK:
            return "ACK";
        case COAP_MESSAGE_RST:
            return "RST";
    }
    return "UNKNOWN";
}

std::string code_string(coap_pdu_code_t code) {
    if (COAP_RESPONSE_CLASS(code) == 0) {
        switch (code) {
            case COAP_REQUEST_CODE_GET:
                return "GET";
            case COAP_REQUEST_CODE_POST:
                return "POST";
            case COAP_REQUEST_CODE_PUT:
                return "PUT";
            case COAP_REQUEST_CODE_DELETE:
                return "DELETE";
            case COAP_REQUEST_CODE_FETCH:
                return "FETCH";
            case COAP_REQUEST_CODE_PATCH:
                return "PATCH";
            case COAP_REQUEST_CODE_IPATCH:
                return "iPATCH";
            case COAP_EMPTY_CODE:
                return "0.00";
            default:
                break;
        }
    }

    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%u.%02u",
                  static_cast<unsigned>(COAP_RESPONSE_CLASS(code)),
                  static_cast<unsigned>(code & 0x1fU));
    return buffer;
}

std::string token_hex(const coap_bin_const_t& token) {
    if (token.length == 0 || token.s == nullptr) {
        return "-";
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(token.length * 2);
    for (std::size_t index = 0; index < token.length; ++index) {
        out.push_back(digits[(token.s[index] >> 4) & 0x0f]);
        out.push_back(digits[token.s[index] & 0x0f]);
    }
    return out;
}

std::optional<std::uint32_t> uint_option_of(const coap_pdu_t* pdu,
                                            coap_option_num_t number) {
    coap_opt_iterator_t iterator{};
    const coap_opt_t* option = coap_check_option(pdu, number, &iterator);
    if (option == nullptr) {
        return std::nullopt;
    }
    return coap_decode_var_bytes(coap_opt_value(option),
                                 coap_opt_length(option));
}

std::optional<std::uint32_t> content_format_of(const coap_pdu_t* pdu) {
    return uint_option_of(pdu, COAP_OPTION_CONTENT_FORMAT);
}

std::optional<std::uint32_t> observe_option_of(const coap_pdu_t* pdu) {
    return uint_option_of(pdu, COAP_OPTION_OBSERVE);
}

void add_uint_option(coap_pdu_t* pdu, coap_option_num_t number,
                     std::uint32_t value) {
    std::uint8_t buffer[4];
    const unsigned int length =
        coap_encode_var_safe(buffer, sizeof(buffer), value);
    coap_add_option(pdu, number, length, buffer);
}

coap_fixed_point_t fixed_point_from_ms(std::uint32_t milliseconds) {
    coap_fixed_point_t value{};
    value.integer_part =
        static_cast<std::uint16_t>(milliseconds / 1000U);
    value.fractional_part =
        static_cast<std::uint16_t>(milliseconds % 1000U);
    return value;
}

coap_fixed_point_t fixed_point_from_double(double value) {
    coap_fixed_point_t result{};
    result.integer_part = static_cast<std::uint16_t>(std::floor(value));
    result.fractional_part = static_cast<std::uint16_t>(
        std::llround((value - std::floor(value)) * 1000.0));
    if (result.fractional_part == 1000) {
        ++result.integer_part;
        result.fractional_part = 0;
    }
    return result;
}

coap_tick_t delay_ticks(std::uint32_t milliseconds) {
    const coap_tick_t ticks =
        (COAP_TICKS_PER_SECOND * static_cast<coap_tick_t>(milliseconds)) /
        1000U;
    return ticks > 0 ? ticks : 1;
}

}  // namespace

Server::Server(const ServerConfig& config, SensorStore& store, Logger& logger)
    : config_(config), store_(store), logger_(logger) {
    if (!config_.resource_path.empty() &&
        config_.resource_path.front() == '/') {
        resource_key_ = config_.resource_path.substr(1);
    } else {
        resource_key_ = config_.resource_path;
    }
}

Server::~Server() {
    if (context_ != nullptr) {
        coap_free_context(context_);
        context_ = nullptr;
    }
    for (DeferredResponse* deferred : pending_responses_) {
        delete deferred;
    }
    pending_responses_.clear();
    coap_cleanup();
}

bool Server::start(std::string& error) {
    coap_startup();

#ifdef LIBCOAP_PACKAGE_VERSION
    logger_.log(LogLevel::Info,
                std::string("using libcoap ") + LIBCOAP_PACKAGE_VERSION);
#endif

    if (config_.log_level == LogLevel::Debug) {
        coap_set_log_level(COAP_LOG_DEBUG);
    } else if (config_.log_level == LogLevel::Error) {
        coap_set_log_level(COAP_LOG_ERR);
    } else if (config_.log_level == LogLevel::Off) {
        coap_set_log_level(COAP_LOG_EMERG);
    } else {
        coap_set_log_level(COAP_LOG_WARN);
    }

    context_ = coap_new_context(nullptr);
    if (context_ == nullptr) {
        error = "cannot create libcoap context";
        return false;
    }

    coap_context_set_block_mode(
        context_, COAP_BLOCK_USE_LIBCOAP | COAP_BLOCK_SINGLE_BODY);

    coap_str_const_t local_address{
        .length = config_.bind_address.size(),
        .s = reinterpret_cast<const std::uint8_t*>(
            config_.bind_address.data()),
    };
    coap_addr_info_t* addresses = coap_resolve_address_info(
        &local_address, config_.port, 0, 0, 0, AI_PASSIVE,
        COAP_URI_SCHEME_COAP_BIT, COAP_RESOLVE_TYPE_LOCAL);
    if (addresses == nullptr) {
        error = "cannot resolve bind address '" + config_.bind_address + "'";
        return false;
    }

    std::size_t endpoint_count = 0;
    for (coap_addr_info_t* address = addresses; address != nullptr;
         address = address->next) {
        if (address->proto != COAP_PROTO_UDP) {
            continue;
        }
        coap_endpoint_t* endpoint =
            coap_new_endpoint(context_, &address->addr, address->proto);
        if (endpoint == nullptr) {
            logger_.log(LogLevel::Warn,
                        "could not create endpoint for " +
                            config_.bind_address + ":" +
                            std::to_string(config_.port));
            continue;
        }
        ++endpoint_count;
        const char* description = coap_endpoint_str(endpoint);
        logger_.log(LogLevel::Info,
                    "listening on " +
                        std::string(description != nullptr ? description
                                                          : "unknown"));
    }
    coap_free_address_info(addresses);

    if (endpoint_count == 0) {
        error = "no UDP endpoint could be created on " +
                config_.bind_address + ":" + std::to_string(config_.port);
        return false;
    }

    const int resource_flags =
        config_.notification_type == MessageType::Confirmable
            ? COAP_RESOURCE_FLAGS_NOTIFY_CON
            : COAP_RESOURCE_FLAGS_NOTIFY_NON;
    resource_ = coap_resource_init(
        coap_make_str_const(resource_key_.c_str()), resource_flags);
    if (resource_ == nullptr) {
        error = "cannot allocate CoAP resource '" + config_.resource_path + "'";
        return false;
    }

    coap_resource_set_userdata(resource_, this);
    coap_register_handler(resource_, COAP_REQUEST_GET, &Server::handle_get);
    coap_register_handler(resource_, COAP_REQUEST_POST, &Server::handle_post);
    coap_resource_set_get_observable(resource_, 1);
    coap_add_attr(resource_, coap_make_str_const("rt"),
                  coap_make_str_const("\"sensor\""), 0);
    coap_add_attr(resource_, coap_make_str_const("title"),
                  coap_make_str_const("\"Latest sensor reading\""), 0);
    coap_add_resource(context_, resource_);

    logger_.log(
        LogLevel::Info,
        "resource " + config_.resource_path +
            " ready (GET returns the latest POSTed reading; Observe enabled, "
            "notifications " +
            to_string(config_.notification_type) + ")");
    return true;
}

int Server::run(const std::atomic<bool>& stop_requested) {
    if (context_ == nullptr) {
        return 1;
    }

    while (!stop_requested.load(std::memory_order_relaxed)) {
        const int result = coap_io_process(context_, 500);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            logger_.log(LogLevel::Error,
                        "coap_io_process failed: " +
                            std::string(std::strerror(errno)));
            return 1;
        }
    }
    return 0;
}

void Server::handle_get(coap_resource_t* resource, coap_session_t* session,
                        const coap_pdu_t* request,
                        const coap_string_t* /*query*/,
                        coap_pdu_t* response) {
    auto* server = static_cast<Server*>(coap_resource_get_userdata(resource));
    if (server != nullptr) {
        server->dispatch(true, session, request, response);
    }
}

void Server::handle_post(coap_resource_t* resource, coap_session_t* session,
                         const coap_pdu_t* request,
                         const coap_string_t* /*query*/,
                         coap_pdu_t* response) {
    auto* server = static_cast<Server*>(coap_resource_get_userdata(resource));
    if (server != nullptr) {
        server->dispatch(false, session, request, response);
    }
}

void Server::dispatch(bool is_get, coap_session_t* session,
                      const coap_pdu_t* request, coap_pdu_t* response) {
    configure_session(session);

    const coap_bin_const_t token = coap_pdu_get_token(request);
    coap_async_t* async = coap_find_async(session, token);
    if (async != nullptr) {
        auto* deferred =
            static_cast<DeferredResponse*>(coap_async_get_app_data(async));
        if (deferred == nullptr) {
            coap_pdu_set_code(response, COAP_RESPONSE_CODE_INTERNAL_ERROR);
            return;
        }

        coap_tick_t now = 0;
        coap_ticks(&now);
        if (now >= deferred->deadline) {
            apply_result(response, deferred->result);
            log_response(session, response, deferred->result);
            update_observe_registry(session, request, deferred->result);
            coap_async_set_app_data(async, nullptr);
            pending_responses_.erase(deferred);
            delete deferred;
            return;
        }

        // The async timer has not fired yet, so this handler invocation cannot
        // be the deferred response. It is an Observe notification delivered
        // while the separate response is still pending; handle it immediately.
    }

    const auto observe = is_get ? observe_option_of(request) : std::nullopt;
    const bool is_notification =
        observe.has_value() && *observe == COAP_OBSERVE_ESTABLISH &&
        observers_.contains(observer_key(session, token));

    if (!is_notification) {
        log_request(session, request);
    }

    HandlerResult result =
        is_get ? process_get() : process_post(session, request);

    // A notification is generated with response type CON or NON and must be
    // filled in immediately. Only a real CON request starts with an ACK
    // response PDU that can be turned into an empty ACK plus separate reply.
    if (config_.response_mode == ResponseMode::Separate &&
        coap_pdu_get_type(request) == COAP_MESSAGE_CON &&
        coap_pdu_get_type(response) == COAP_MESSAGE_ACK) {
        auto deferred = std::make_unique<DeferredResponse>();
        deferred->result = result;

        const coap_tick_t delay = delay_ticks(config_.separate_delay_ms);
        coap_tick_t now = 0;
        coap_ticks(&now);
        deferred->deadline = now + delay;

        coap_async_t* registered_async =
            coap_register_async(session, request, delay);
        if (registered_async != nullptr) {
            // Record the subscription now: libcoap already created it before
            // calling the GET handler, and notifications may arrive before
            // this separate response is due.
            update_observe_registry(session, request, result);
            DeferredResponse* raw = deferred.release();
            pending_responses_.insert(raw);
            coap_async_set_app_data(registered_async, raw);
            log_empty_ack(session, request);
            return;
        }

        logger_.log(LogLevel::Warn,
                    "could not register separate response; falling back to "
                    "piggyback");
    }

    apply_result(response, result);
    log_response(session, response, result,
                 is_notification ? "notify" : "tx");
    if (!is_notification) {
        update_observe_registry(session, request, result);
    }
}

Server::HandlerResult Server::process_get() const {
    const SensorReading* reading = store_.latest();
    if (reading == nullptr) {
        HandlerResult result;
        result.code = COAP_RESPONSE_CODE_NOT_FOUND;
        return result;
    }

    HandlerResult result;
    result.code = COAP_RESPONSE_CODE_CONTENT;
    result.payload = reading->payload;
    result.content_format = reading->content_format;
    result.include_content_format = true;
    result.include_max_age = true;
    return result;
}

Server::HandlerResult Server::process_post(coap_session_t* session,
                                           const coap_pdu_t* request) {
    std::size_t size = 0;
    const std::uint8_t* data = nullptr;
    (void)coap_get_data(request, &size, &data);

    if (size == 0 || data == nullptr) {
        HandlerResult result;
        result.code = COAP_RESPONSE_CODE_BAD_REQUEST;
        return result;
    }
    if (size > config_.max_payload_bytes) {
        HandlerResult result;
        result.code = COAP_RESPONSE_CODE_REQUEST_TOO_LARGE;
        return result;
    }

    std::uint16_t content_format = config_.default_content_format;
    const auto request_format = content_format_of(request);
    if (request_format.has_value()) {
        if (*request_format > 0xffffU) {
            HandlerResult result;
            result.code = COAP_RESPONSE_CODE_BAD_REQUEST;
            return result;
        }
        content_format = static_cast<std::uint16_t>(*request_format);
    }

    const SensorReading& reading = store_.update(
        std::vector<std::uint8_t>(data, data + size), content_format,
        peer_string(session));

    std::ostringstream message;
    message << "stored reading #" << reading.sequence << " ("
            << reading.payload.size() << " bytes) from " << reading.source;
    logger_.log(LogLevel::Debug, message.str());

    if (coap_resource_notify_observers(resource_, nullptr) != 0) {
        logger_.log(LogLevel::Debug,
                    "scheduled Observe notification for the new reading");
    }

    HandlerResult result;
    result.code = COAP_RESPONSE_CODE_CHANGED;
    return result;
}

void Server::apply_result(coap_pdu_t* response,
                          const HandlerResult& result) {
    coap_pdu_set_code(response, result.code);
    if (result.payload.empty()) {
        return;
    }

    if (result.include_content_format) {
        add_uint_option(response, COAP_OPTION_CONTENT_FORMAT,
                        result.content_format);
    }
    if (result.include_max_age) {
        add_uint_option(response, COAP_OPTION_MAXAGE, config_.max_age_seconds);
    }

    if (coap_add_data(response, result.payload.size(), result.payload.data()) ==
        0) {
        coap_pdu_set_code(response, COAP_RESPONSE_CODE_INTERNAL_ERROR);
    }
}

void Server::configure_session(coap_session_t* session) const {
    coap_session_set_ack_timeout(session,
                                 fixed_point_from_ms(config_.ack_timeout_ms));
    coap_session_set_ack_random_factor(
        session, fixed_point_from_double(config_.ack_random_factor));
    coap_session_set_max_retransmit(session, config_.max_retransmit);
}

void Server::update_observe_registry(coap_session_t* session,
                                     const coap_pdu_t* request,
                                     const HandlerResult& result) {
    if (coap_pdu_get_code(request) != COAP_REQUEST_CODE_GET) {
        return;
    }
    const auto action = observe_option_of(request);
    if (!action.has_value()) {
        return;
    }

    const std::string key =
        observer_key(session, coap_pdu_get_token(request));
    if (*action == COAP_OBSERVE_CANCEL) {
        observers_.erase(key);
        return;
    }
    if (*action != COAP_OBSERVE_ESTABLISH) {
        return;
    }

    if (COAP_RESPONSE_CLASS(result.code) == 2) {
        observers_.insert(key);
    } else {
        // libcoap removes the subscription when the GET is not successful.
        observers_.erase(key);
    }
}

std::string Server::observer_key(coap_session_t* session,
                                 const coap_bin_const_t& token) const {
    return peer_string(session) + '#' + token_hex(token);
}

void Server::log_request(coap_session_t* session,
                         const coap_pdu_t* request) const {
    std::size_t size = 0;
    const std::uint8_t* data = nullptr;
    (void)coap_get_data(request, &size, &data);

    MessageRecord record;
    record.when = std::chrono::system_clock::now();
    record.event = "rx";
    record.peer = peer_string(session);
    record.type = pdu_type_string(coap_pdu_get_type(request));
    record.code = code_string(coap_pdu_get_code(request));
    record.uri = config_.resource_path;
    record.mid = static_cast<std::uint16_t>(coap_pdu_get_mid(request));
    record.token = token_hex(coap_pdu_get_token(request));
    record.payload_bytes = size;
    const auto request_format = content_format_of(request);
    if (request_format.has_value()) {
        record.content_format = static_cast<std::int64_t>(*request_format);
    }
    if (config_.log_payload) {
        record.payload_preview = payload_preview(
            data, size, config_.log_payload_max_bytes);
    }
    logger_.message(record);
}

void Server::log_response(coap_session_t* session, const coap_pdu_t* response,
                          const HandlerResult& result,
                          const char* event) const {
    MessageRecord record;
    record.when = std::chrono::system_clock::now();
    record.event = event;
    record.peer = peer_string(session);
    record.type = pdu_type_string(coap_pdu_get_type(response));
    record.code = code_string(result.code);
    record.uri = config_.resource_path;
    record.mid = static_cast<std::uint16_t>(coap_pdu_get_mid(response));
    record.token = token_hex(coap_pdu_get_token(response));
    record.payload_bytes = result.payload.size();
    if (result.include_content_format) {
        record.content_format = result.content_format;
    }
    if (config_.log_payload) {
        record.payload_preview = payload_preview(
            result.payload.data(), result.payload.size(),
            config_.log_payload_max_bytes);
    }
    logger_.message(record);
}

void Server::log_empty_ack(coap_session_t* session,
                           const coap_pdu_t* request) const {
    MessageRecord record;
    record.when = std::chrono::system_clock::now();
    record.event = "ack";
    record.peer = peer_string(session);
    record.type = "ACK";
    record.code = "0.00";
    record.uri = config_.resource_path;
    record.mid = static_cast<std::uint16_t>(coap_pdu_get_mid(request));
    record.token = "-";
    logger_.message(record);
}

}  // namespace coap_sensor
