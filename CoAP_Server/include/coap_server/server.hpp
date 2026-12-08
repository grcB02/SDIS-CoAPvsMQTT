#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include <coap3/coap.h>

#include "coap_server/config.hpp"
#include "coap_server/logger.hpp"
#include "coap_server/sensor_store.hpp"

namespace coap_sensor {

class Server {
  public:
    Server(const ServerConfig& config, SensorStore& store, Logger& logger);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(std::string& error);
    int run(const std::atomic<bool>& stop_requested);

  private:
    struct HandlerResult {
        coap_pdu_code_t code = COAP_RESPONSE_CODE_INTERNAL_ERROR;
        std::vector<std::uint8_t> payload;
        std::uint16_t content_format = 0;
        bool include_content_format = false;
        bool include_max_age = false;
    };

    struct DeferredResponse {
        HandlerResult result;
        coap_tick_t deadline = 0;
    };

    static void handle_get(coap_resource_t* resource,
                           coap_session_t* session,
                           const coap_pdu_t* request,
                           const coap_string_t* query,
                           coap_pdu_t* response);
    static void handle_post(coap_resource_t* resource,
                            coap_session_t* session,
                            const coap_pdu_t* request,
                            const coap_string_t* query,
                            coap_pdu_t* response);

    void dispatch(bool is_get, coap_session_t* session,
                  const coap_pdu_t* request, coap_pdu_t* response);
    HandlerResult process_get() const;
    HandlerResult process_post(coap_session_t* session,
                               const coap_pdu_t* request);

    void apply_result(coap_pdu_t* response, const HandlerResult& result);
    void configure_session(coap_session_t* session) const;
    void update_observe_registry(coap_session_t* session,
                                 const coap_pdu_t* request,
                                 const HandlerResult& result);
    std::string observer_key(coap_session_t* session,
                             const coap_bin_const_t& token) const;
    void log_request(coap_session_t* session,
                     const coap_pdu_t* request) const;
    void log_response(coap_session_t* session, const coap_pdu_t* response,
                      const HandlerResult& result,
                      const char* event = "tx") const;
    void log_empty_ack(coap_session_t* session,
                       const coap_pdu_t* request) const;

    const ServerConfig& config_;
    SensorStore& store_;
    Logger& logger_;
    std::string resource_key_;
    coap_context_t* context_ = nullptr;
    coap_resource_t* resource_ = nullptr;
    std::set<DeferredResponse*> pending_responses_;
    std::set<std::string> observers_;
};

}  // namespace coap_sensor
