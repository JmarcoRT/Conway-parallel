#pragma once

#include <string>

namespace conway::cluster {

struct Options {
    bool server{false};
    bool interactive{false};
    int clients{0};
    int id{0};
    std::string plan;
    std::string port_name;
    std::string pattern{"patterns/glider.txt"};
    std::string metrics_path;
    std::string board_path;
    std::string hostname;
    std::string address;
    std::string session_id;
    int steps{30};
};

Options parse_options(int argc, char** argv);

}
