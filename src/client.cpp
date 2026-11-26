#include "utils.hpp"
#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

// Socket Configs
#define PORT_NO 1234            // Port number
#define IP_ADDR INADDR_LOOPBACK // 127.0.0.1

#define MAX_MSG_LEN 4069

/*
    Usage:
        ./client           interactive mode (type commands at the prompt)
        ./client --demo    send a fixed list of sample commands and exit
*/

// ---------------- Connection ----------------

int connect_to_server() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        return -1;
    }

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;             // IPv4
    addr.sin_port = htons(PORT_NO);        // port number
    addr.sin_addr.s_addr = htonl(IP_ADDR); // IP addr

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        close(fd);
        return -1;
    }
    return fd;
}

// ---------------- Request ----------------

int32_t send_req_cmd(int fd, const std::vector<std::string> &cmd) {
    uint32_t len = 4;
    for (const std::string &s : cmd) {
        len += 4 + s.size();
    }
    if (len > MAX_MSG_LEN) {
        std::cerr << "(error) command too long" << std::endl;
        return -2;
    }

    char wbuf[4 + MAX_MSG_LEN];

    // write full msg size
    memcpy(&wbuf[0], &len, 4); // assume little endian

    // write no. of strings
    uint32_t n = cmd.size();
    memcpy(&wbuf[4], &n, 4);

    // for each str in cmd: write size(str), then str
    size_t cur = 8;
    for (const std::string &s : cmd) {
        uint32_t p = (uint32_t)s.size();
        memcpy(&wbuf[cur], &p, 4);
        memcpy(&wbuf[cur + 4], s.data(), s.size());
        cur += 4 + s.size();
    }

    return write_all(fd, wbuf, 4 + len);
}

// ---------------- Response ----------------

const char *status_name(uint32_t status) {
    switch (status) {
    case OK: return "OK";
    case UNKNOWN_CMD: return "UNKNOWN_CMD: unknown command or wrong number of arguments";
    case RES_NX: return "RES_NX: entry not found";
    case RES_ERR: return "RES_ERR: error generating response";
    case ERR_BAD_ARG: return "ERR_BAD_ARG: bad arguments";
    case ERR_BAD_TYPE: return "ERR_BAD_TYPE: wrong type for this action";
    default: return "unknown status";
    }
}

// Decode one TLV value from [curr, end) and print it.
// Returns false on a malformed payload.
bool print_value(const uint8_t *&curr, const uint8_t *end,
                 const std::string &indent) {
    uint8_t tag = 0;
    if (!read_u8(curr, end, tag)) {
        return false;
    }

    switch (tag) {
    case TAG_NIL:
        std::cout << indent << "(nil)" << std::endl;
        return true;

    case TAG_STR: {
        uint32_t len = 0;
        std::string s;
        if (!read_u32(curr, end, len) || !read_str(curr, end, len, s)) {
            return false;
        }
        std::cout << indent << "\"" << s << "\"" << std::endl;
        return true;
    }

    case TAG_INT: {
        uint64_t v = 0;
        if (!read_i64(curr, end, v)) {
            return false;
        }
        std::cout << indent << "(integer) " << (int64_t)v << std::endl;
        return true;
    }

    case TAG_DBL: {
        double v = 0;
        if (!read_dbl(curr, end, v)) {
            return false;
        }
        std::cout << indent << "(double) " << v << std::endl;
        return true;
    }

    case TAG_ARR: {
        uint32_t n = 0;
        if (!read_u32(curr, end, n)) {
            return false;
        }
        if (n == 0) {
            std::cout << indent << "(empty array)" << std::endl;
        }
        for (uint32_t i = 0; i < n; i++) {
            std::cout << indent << (i + 1) << ")" << std::endl;
            if (!print_value(curr, end, indent + "   ")) {
                return false;
            }
        }
        return true;
    }

    default:
        std::cout << indent << "(unknown tag " << int(tag) << ")" << std::endl;
        return false;
    }
}

// Read one full response from the server and print it.
// Returns 0 on success, -1 if the connection failed.
int32_t get_res(int fd) {
    // read resp. length
    uint32_t len = 0;
    if (read_full(fd, (char *)&len, 4)) {
        return -1;
    }
    if (len < 4 || len > MAX_MSG_LEN) {
        std::cerr << "(error) bad response length: " << len << std::endl;
        return -1;
    }

    // read the whole body: [status][data...]
    std::vector<uint8_t> body(len);
    if (read_full(fd, (char *)body.data(), len)) {
        return -1;
    }

    uint32_t status = 0;
    memcpy(&status, body.data(), 4);

    if (status != OK) {
        std::cout << "(status) " << status_name(status) << std::endl;
    }

    const uint8_t *curr = body.data() + 4;
    const uint8_t *end = body.data() + body.size();
    if (curr < end && !print_value(curr, end, "")) {
        std::cerr << "(error) malformed response" << std::endl;
    }

    return 0;
}

// ---------------- Modes ----------------

int run_demo(int fd) {
    std::vector<std::vector<std::string>> cmd_list = {
        // Hashmap Commands
        {"set", "user:1:name", "Alice"},
        {"set", "user:2:name", "Bob"},
        {"set", "user:3:name", "Charlie"},
        {"get", "user:2:name"},
        {"expire", "user:1:name", "5000"},
        {"persist", "user:1:name"},
        {"del", "user:3:name"},

        // Sorted Set (ZSet) Commands
        {"zadd", "leaderboard", "100", "Alice"},
        {"zadd", "leaderboard", "200", "Bob"},
        {"zadd", "leaderboard", "150", "Charlie"},
        {"zadd", "leaderboard", "250", "Diana"},
        {"zadd", "leaderboard", "180", "Eve"},
        {"zscore", "leaderboard", "Bob"},
        {"zrem", "leaderboard", "Alice"},

        // Sorted Set traversal queries
        {"zquery", "leaderboard", "150", "Charlie", "0", "3"},
        {"zquery", "leaderboard", "200", "Bob", "0", "2"}};

    // pipelined: send everything first, then read all responses
    for (const auto &cmd : cmd_list) {
        if (send_req_cmd(fd, cmd)) {
            std::cerr << "Unable to send data to server" << std::endl;
            return EXIT_FAILURE;
        }
    }

    for (const auto &cmd : cmd_list) {
        std::cout << ">";
        for (const auto &c : cmd) {
            std::cout << " " << c;
        }
        std::cout << std::endl;

        if (get_res(fd)) {
            std::cerr << "Unable to get data from server" << std::endl;
            return EXIT_FAILURE;
        }
    }

    return EXIT_SUCCESS;
}

void print_help() {
    std::cout << "Commands:\n"
                 "  set <key> <value>\n"
                 "  get <key>\n"
                 "  del <key>\n"
                 "  expire <key> <ms>\n"
                 "  persist <key>\n"
                 "  zadd <key> <score> <name>\n"
                 "  zrem <key> <name>\n"
                 "  zscore <key> <name>\n"
                 "  zquery <key> <score> <name> <offset> <limit>\n"
                 "  help | quit\n";
}

int run_interactive(int fd) {
    std::cout << "Connected to Kache at 127.0.0.1:" << PORT_NO
              << ". Type 'help' for commands, 'quit' to exit." << std::endl;

    std::string line;
    while (true) {
        std::cout << "kache> " << std::flush;
        if (!std::getline(std::cin, line)) {
            std::cout << std::endl;
            break; // Ctrl-D
        }

        // split on whitespace
        std::vector<std::string> cmd;
        std::istringstream iss(line);
        for (std::string tok; iss >> tok;) {
            cmd.push_back(tok);
        }

        if (cmd.empty()) {
            continue;
        }
        if (cmd[0] == "quit" || cmd[0] == "exit") {
            break;
        }
        if (cmd[0] == "help") {
            print_help();
            continue;
        }

        // The server drops connections idle for more than 5s, so if the
        // request fails, reconnect once and retry.
        for (int attempt = 0; attempt < 2; attempt++) {
            int32_t err = send_req_cmd(fd, cmd);
            if (err == -2) {
                break; // command too long, nothing to retry
            }
            if (err == 0 && get_res(fd) == 0) {
                break; // success
            }

            close(fd);
            fd = connect_to_server();
            if (fd < 0) {
                std::cerr << "(error) lost connection to server" << std::endl;
                return EXIT_FAILURE;
            }
            if (attempt == 0) {
                std::cout << "(reconnected after idle timeout)" << std::endl;
            } else {
                std::cerr << "(error) request failed" << std::endl;
            }
        }
    }

    close(fd);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    // writing to a socket the server already closed must not kill us
    signal(SIGPIPE, SIG_IGN);

    int fd = connect_to_server();
    if (fd < 0) {
        std::cerr << "Unable to connect to server at 127.0.0.1:" << PORT_NO
                  << " (is ./build/prod/main running?)" << std::endl;
        return EXIT_FAILURE;
    }

    if (argc > 1 && std::string(argv[1]) == "--demo") {
        int rv = run_demo(fd);
        close(fd);
        return rv;
    }

    return run_interactive(fd);
}
