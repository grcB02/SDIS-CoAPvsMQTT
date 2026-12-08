#include "coap_server/logger.hpp"

#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace coap_sensor {
namespace {

std::string format_timestamp(std::chrono::system_clock::time_point when) {
    const auto seconds =
        std::chrono::time_point_cast<std::chrono::seconds>(when);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            when - seconds)
                            .count();
    const std::time_t time = std::chrono::system_clock::to_time_t(seconds);

    std::tm utc{};
    gmtime_r(&time, &utc);

    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3)
        << std::setfill('0') << millis << 'Z';
    return out.str();
}

std::int64_t unix_millis(std::chrono::system_clock::time_point when) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               when.time_since_epoch())
        .count();
}

std::string csv_quote(std::string_view value) {
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back('"');
    for (char character : value) {
        if (character == '"') {
            quoted.push_back('"');
        }
        quoted.push_back(character);
    }
    quoted.push_back('"');
    return quoted;
}

std::string hex_byte(unsigned char value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.push_back(digits[(value >> 4) & 0x0f]);
    out.push_back(digits[value & 0x0f]);
    return out;
}

}  // namespace

std::string payload_preview(const std::uint8_t* data, std::size_t length,
                            std::size_t max_bytes) {
    if (data == nullptr || length == 0 || max_bytes == 0) {
        return {};
    }

    const std::size_t shown = length < max_bytes ? length : max_bytes;
    std::string preview;
    preview.reserve(shown * 2);
    for (std::size_t index = 0; index < shown; ++index) {
        const unsigned char value = data[index];
        if (value >= 0x20 && value <= 0x7e && value != '\\' && value != '"') {
            preview.push_back(static_cast<char>(value));
        } else if (value == '\\' || value == '"') {
            preview.push_back('\\');
            preview.push_back(static_cast<char>(value));
        } else {
            preview += "\\x";
            preview += hex_byte(value);
        }
    }
    if (length > shown) {
        preview += "...";
    }
    return preview;
}

Logger::Logger(LogLevel level, bool log_payload)
    : level_(level), log_payload_(log_payload) {}

bool Logger::open_csv(const std::string& path, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    csv_.open(path, std::ios::out | std::ios::app);
    if (!csv_) {
        error = "cannot open CSV log file '" + path + "'";
        return false;
    }

    if (csv_.tellp() == std::streampos(0)) {
        csv_ << "timestamp_utc,timestamp_unix_ms,event,peer,type,code,uri,mid,"
                "token,payload_bytes,content_format,payload_preview\n";
    }
    csv_.flush();
    return true;
}

void Logger::log(LogLevel level, std::string_view message) {
    if (static_cast<int>(level) < static_cast<int>(level_)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    write_stdout(level, message);
}

void Logger::message(const MessageRecord& record) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(LogLevel::Info) >= static_cast<int>(level_)) {
        std::ostringstream line;
        line << format_timestamp(record.when) << " INFO " << record.event
             << " peer=" << record.peer << " type=" << record.type
             << " code=" << record.code << " uri=" << record.uri
             << " mid=" << record.mid << " token=" << record.token
             << " bytes=" << record.payload_bytes;
        if (record.content_format >= 0) {
            line << " cf=" << record.content_format;
        }
        if (log_payload_ && !record.payload_preview.empty()) {
            line << " payload=\"" << record.payload_preview << '"';
        }
        line << '\n';
        std::cout << line.str();
        std::cout.flush();
    }

    if (csv_.is_open()) {
        write_csv(record);
    }
}

void Logger::write_stdout(LogLevel level, std::string_view message) {
    std::cout << format_timestamp(std::chrono::system_clock::now()) << ' '
              << to_string(level) << ' ' << message << '\n';
    std::cout.flush();
}

void Logger::write_csv(const MessageRecord& record) {
    csv_ << format_timestamp(record.when) << ',' << unix_millis(record.when)
         << ',' << csv_quote(record.event) << ',' << csv_quote(record.peer)
         << ',' << csv_quote(record.type) << ',' << csv_quote(record.code)
         << ',' << csv_quote(record.uri) << ',' << record.mid << ','
         << csv_quote(record.token) << ',' << record.payload_bytes << ',';
    if (record.content_format >= 0) {
        csv_ << record.content_format;
    }
    csv_ << ',' << csv_quote(record.payload_preview) << '\n';
    csv_.flush();
}

}  // namespace coap_sensor
