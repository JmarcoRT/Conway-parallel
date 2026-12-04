#include "app/simulation/pattern_preview.hpp"

#include "input/input.hpp"
#include "../experiments/experiment_input_detail.hpp"

#include <exception>
#include <algorithm>

namespace conway::app {

void CatalogPreview::close() {
    if(session_) {session_->pause();session_->close();retiring_.push_back(std::move(session_));}
}
void CatalogPreview::poll() {
    if(session_)session_->poll();
    for(auto& old:retiring_)old->poll();
    std::erase_if(retiring_,[](const auto& old){return old->closed();});
}
void CatalogPreview::selectValidated(PatternEntry entry,InputData input) {
    // Construct before replacing the candidate; failed validation preserves it.
    auto next=std::make_unique<SimulationSession>(input,Engine::Sequential,defaultMPIOptions(),notify_,true);
    close();initial_=std::move(input);entry_=std::move(entry);session_=std::move(next);error_.clear();
}
void CatalogPreview::select(const PatternEntry& entry, const InputPreflight& preflight) {
    try {
        if(!entry.valid())throw std::runtime_error(entry.error);
        selectValidated(entry,loadInput(entry.path, preflight));
    } catch(const std::exception& error) {close();initial_.reset();entry_=entry;error_=error.what();}
}

std::size_t CatalogPreview::retainedPayload() const {
    using detail::checkedAdd;
    using detail::checkedMultiply;
    auto bytes = initial_ ? initial_->cells.capacity() : 0;
    const auto include = [&](const SimulationSession& session) {
        const auto& game = session.game();
        const auto padded = checkedMultiply(checkedAdd(game.width(), 2), checkedAdd(game.height(), 2));
        // An asynchronous preview can hold UI, worker and delivery Games plus a job's input copy.
        bytes = checkedAdd(bytes, checkedAdd(checkedMultiply(6, padded),
                                             checkedMultiply(2, session.retainedInputBytes())));
    };
    if (session_) include(*session_);
    for (const auto& session : retiring_) include(*session);
    return bytes;
}

PatternPreview buildPatternPreview(const PatternEntry& entry) {
    PatternPreview preview;
    if (!entry.valid()) {
        preview.error = "No se puede previsualizar " + entry.name + ": " +
            entry.error;
        return preview;
    }

    try {
        const InputData input = loadInput(entry.path);
        preview.current.emplace(input);
        preview.next.emplace(*preview.current);
        preview.next->step();
    } catch (const std::exception& error) {
        preview.current.reset();
        preview.next.reset();
        preview.error = "No se pudo generar la vista previa de " + entry.name +
            ": " + error.what();
    }
    return preview;
}

}
