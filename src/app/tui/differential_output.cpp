#include "differential_output.hpp"

#include <utility>

namespace conway::app {

void DifferentialOutputBuffer::setFrame(std::string frame, int width, int height) {
    frameRows_.clear();
    std::size_t start = 0;
    while (true) {
        const std::size_t end = frame.find("\r\n", start);
        frameRows_.push_back(frame.substr(start, end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 2;
    }
    width_ = width;
    height_ = height;
    framePending_ = true;
}

DifferentialOutputBuffer::int_type DifferentialOutputBuffer::overflow(int_type character) {
    if (traits_type::eq_int_type(character, traits_type::eof())) {
        return traits_type::not_eof(character);
    }
    pending_.push_back(traits_type::to_char_type(character));
    return character;
}

std::streamsize DifferentialOutputBuffer::xsputn(const char* data, std::streamsize size) {
    pending_.append(data, static_cast<std::size_t>(size));
    return size;
}

int DifferentialOutputBuffer::sync() {
    bool written = true;
    if (framePending_) {
        written = drawFrame();
        if (written) {
            framePending_ = false;
            pending_.clear();
        }
    } else if (!pending_.empty()) {
        const auto size = static_cast<std::streamsize>(pending_.size());
        written = destination_->sputn(pending_.data(), size) == size;
        if (written) {
            pending_.clear();
        }
    }
    const int flushStatus = destination_->pubsync();
    return written && flushStatus == 0 ? 0 : -1;
}

bool DifferentialOutputBuffer::drawFrame() {
    const bool resized = width_ != previousWidth_ || height_ != previousHeight_;
    std::string output;
    if (resized && !previousRows_.empty()) {
        output += "\x1b[2J";
    }
    for (std::size_t row = 0; row < frameRows_.size(); ++row) {
        if (!resized && row < previousRows_.size() &&
            frameRows_[row] == previousRows_[row]) {
            continue;
        }
        output += "\x1b[" + std::to_string(row + 1) + ";1H";
        output += frameRows_[row];
        // Rows span the terminal width; EL here can erase the last cell.
        output += "\x1b[0m";
    }
    if (previousRows_.empty()) {
        output += "\x1b[?25l";
    }
    const auto size = static_cast<std::streamsize>(output.size());
    if (destination_->sputn(output.data(), size) != size) {
        return false;
    }
    previousRows_ = frameRows_;
    previousWidth_ = width_;
    previousHeight_ = height_;
    return true;
}

}  // namespace conway::app
