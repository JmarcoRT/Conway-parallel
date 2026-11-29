#pragma once
#include "app/experiment_form.hpp"
#include <ftxui/component/component.hpp>
#include <functional>
#include <string>

namespace conway::app {
// Getters always consult live application state; the view owns only draft text.
ftxui::Component makeExperimentFormView(
    bool scaling, std::function<const InputData*()> input,
    std::function<std::string()> patternName, std::function<int()> currentThreads,
    std::function<ftxui::Element(ftxui::Element)> focusedStyle,
    std::function<std::string(bool, ExperimentFormConfig)> submit,
    std::function<ClusterBenchmarkMemoryContext()> clusterMemory = {}, std::function<void()> choosePattern = {});
} // namespace conway::app
