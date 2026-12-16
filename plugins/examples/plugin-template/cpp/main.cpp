#include <csignal>
#include <iostream>
#include <string>

namespace {

volatile std::sig_atomic_t g_stopRequested = 0;

void handleSignal(int) {
    g_stopRequested = 1;
}

std::string jsonEscape(const std::string &input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

std::string extractFieldString(const std::string &json, const std::string &key) {
    const std::string needle = "\"" + key + "\"";
    const size_t kpos = json.find(needle);
    if (kpos == std::string::npos)
        return {};
    const size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string::npos)
        return {};
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos)
        return {};
    std::string val;
    for (size_t i = q1 + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            val.push_back(json[i + 1]);
            ++i;
            continue;
        }
        if (json[i] == '"')
            return val;
        val.push_back(json[i]);
    }
    return {};
}

long long extractFieldId(const std::string &json) {
    const std::string needle = "\"id\"";
    const size_t kpos = json.find(needle);
    if (kpos == std::string::npos)
        return 0;
    const size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string::npos)
        return 0;
    size_t pos = colon + 1;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t'))
        ++pos;
    if (pos >= json.size())
        return 0;
    try {
        return std::stoll(json.substr(pos));
    } catch (...) {
        return 0;
    }
}

} // namespace

int main(int argc, char *argv[]) {
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--describe") {
            std::cout << "{\"id\":\"com.example.quesail-plugin\",\"apiVersion\":1,\"extensionPoints\":[\"workspaceTool\"]}\n";
            return 0;
        }
    }

    std::string line;
    while (!g_stopRequested && std::getline(std::cin, line)) {
        if (line.empty())
            continue;
        const long long id = extractFieldId(line);
        const std::string method = extractFieldString(line, "method");
        if (method == "plugin.handshake") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"result\":{\"id\":\"com.example.quesail-plugin\",\"apiVersion\":1,"
                         "\"capabilities\":[\"workspaceTool\"],\"methods\":[\"plugin.handshake\",\"tool.execute\"]}}\n";
        } else if (method == "tool.execute") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"result\":{\"ok\":true,\"echo\":\"" << jsonEscape(method) << "\"}}\n";
        } else {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}\n";
        }
        std::cout.flush();
    }
    return 0;
}
