#pragma once

#include <streambuf>
#include <string>
#include <vector>

namespace conway::app {

// FTXUI v5 writes a full raster per draw; keep its event loop but emit only
// rows whose rendered pixels changed.
class DifferentialOutputBuffer final : public std::streambuf {
public:
    explicit DifferentialOutputBuffer(std::streambuf* destination)
        : destination_(destination) {}

    void setFrame(std::string frame, int width, int height);

protected:
    int_type overflow(int_type character) override;
    std::streamsize xsputn(const char* data, std::streamsize size) override;
    int sync() override;

private:
    bool drawFrame();

    std::streambuf* destination_;
    std::string pending_;
    std::vector<std::string> frameRows_;
    std::vector<std::string> previousRows_;
    int width_{0};
    int height_{0};
    int previousWidth_{0};
    int previousHeight_{0};
    bool framePending_{false};
};

}  // namespace conway::app
