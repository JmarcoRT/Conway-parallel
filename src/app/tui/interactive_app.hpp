#pragma once

#include "../cluster/cluster_benchmark_memory.hpp"
#include "app/tui/ftxui_app.hpp"

#include "app/experiments/benchmark.hpp"
#include "app/cluster/cluster_benchmark.hpp"
#include "app/experiments/experiment_csv.hpp"
#include "app/cluster/cluster_session.hpp"
#include "app/didactic/cluster_didactic_view.hpp"
#include "app/tui/experiment_form_view.hpp"
#include "app/experiments/experiment_execution.hpp"
#include "app/tui/comparison_view.hpp"
#include "app/tui/scaling_view.hpp"
#include "ui/responsive_layout.hpp"
#include "ui/allocated_element.hpp"
#include "ui/theme.hpp"
#include <unistd.h>
#include "app/tui/cluster_run_view.hpp"
#include "home_view.hpp"
#include "local_run_view.hpp"
#include "../experiments/experiment_input_detail.hpp"
#include "board_elements.hpp"
#include "chrome.hpp"
#include "differential_output.hpp"
#include "interactive_state.hpp"
#include "result_text.hpp"
#include "app/console/controls.hpp"
#include "app/didactic/didactic_session.hpp"
#include "app/didactic/mpi_didactic_view.hpp"
#include "app/simulation/pattern_catalog.hpp"
#include "app/simulation/pattern_preview.hpp"
#include "app/simulation/simulation.hpp"
#include "app/simulation/cuda_info.hpp"
#include "app/didactic/cuda_didactic_session.hpp"
#include "ui/cuda_didactic_view.hpp"
#include "ui/board_renderer.hpp"
#include "app/simulation/thread_config.hpp"
#include "core/engines/openmp.hpp"
#include "input/input.hpp"
#include "mpi/counts.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <omp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <streambuf>
#include <thread>
#include <utility>
#include <vector>

namespace conway::app {

using ftxui::Element;
using ftxui::Event;
using namespace std::chrono_literals;

// Root FTXUI component. Method definitions are grouped by screen in the .cpp files next to this header.
class InteractiveApp final : public ftxui::ComponentBase {
public:
    InteractiveApp(ftxui::ScreenInteractive& screen, DifferentialOutputBuffer& output,
                   ExperimentExecution::Backend backend = {}, std::unique_ptr<DidacticController> didactic = {});
    ~InteractiveApp() override;
    Element Render() override;
    ftxui::Component ActiveChild() override;
    bool OnEvent(Event event) override;

private:
    // Event handling, split by screen (see OnEvent for the dispatch order).
    bool handleRefresh();
    void syncClusterState();
    bool pollSessions();
    bool exitIfDrained();
    void runPlaybackTick(bool didacticBecameReady);
    std::optional<bool> handleClusterBenchmarkEvent(const Event& event);
    bool handleCudaDidacticEvent(const Event& event);
    std::optional<bool> handleSimulationEvent(const Event& event);
    std::optional<bool> handleResultEvent(const Event& event);
    std::optional<bool> handleMPIDidacticEvent(const Event& event);
    std::optional<bool> handlePatternEvent(const Event& event);
    std::optional<bool> handleViewEvent(const Event& event);
    std::optional<bool> handleDidacticEvent(const Event& event);
    std::optional<bool> handleInputSubmit(const Event& event);
    static constexpr unsigned kPlaybackEvent = 1U;
    static constexpr unsigned kBenchmarkEvent = 2U;
    void armDidacticTimer();
    void schedulePlaybackTick(std::chrono::milliseconds delay=150ms);
    void stopCudaPlayback();
    void scheduleCudaPlayback();
    void restartCudaPlaybackTimer();
    static ftxui::Component makeMenu(
        std::vector<std::string>& items,
        int& selection,
        std::function<void()> onEnter,
        std::function<void()> onChange = {}
    );
    ftxui::Component makePathInput();
    ftxui::Component makeMPIInput();
    ftxui::Component makeThreadInput();
    ftxui::Component activeComponent() const;
    void refreshPatterns();
    bool handlePatternNavigationBoundary(const Event& event);
    void updateCatalogPreview();
    void openCatalog(Page destination=Page::Main);
    void leaveCatalog();
    void refreshCuda(core::CudaBlockSize block);
    bool isDidacticEngineMenu() const;
    void openEngines(Page destination=Page::Main);
    bool applyNormalConfiguration(Engine engine,core::CudaBlockSize block);
    void selectCudaBlock();
    void startNormal();
    void startCudaDidactic();
    Element renderCudaDidactic();
    Element renderNormal();
    void openResources(Page destination=Page::Main);
    void selectMain();
    void selectBenchmarkOption();
    void selectPattern();
    void usePattern();
    void selectPatternAction();
    void selectEngine();
    void applyHybridDraft();
    void applyMPIDraft();
    void selectThreadOption();
    void loadPathDraft();
    void applyThreadDraft();
    void startDidactic();
    void resetMPIView();
    void createDidactic();
    void createDidactic(Engine engine,int processes,int threadsPerRank=0);
    void startBenchmark();
    void receiveBenchmarkResult();
    bool handleShortcut(const std::string& key);
    void goBack();
    void makeClusterForm();
    void openCluster();
    bool clusterCanStart() const;
    void startClusterGroup();
    bool handleClusterEvent(const Event& event);
    static std::string clusterPhaseLabel(ClusterPhase phase);
    Element renderCluster();
    Element renderClusterSetup();
    void startClusterDidactic(ClusterSession::Operation operation, std::string name);
    void armClusterPlayback();
    void requestClusterStep();
    void advanceClusterStage();
    void resetClusterBoard();
    void pollClusterDidactic();
    void leaveClusterDidactic();
    bool handleClusterDidactic(const Event& event);
    Element renderClusterDidactic();
    Element renderClusterCapture(DidacticStage stage, int width, int height);
    Element renderMain();
    Element renderMainMenu(int width, int height, int& naturalHeight, bool allowDescriptions);
    void startHomeTicker();
    bool showsDensePage() const;
    Element scrollDetail(std::vector<Element> rows);
    Element viewportLabel(const ui::BoardViewport& view, std::size_t height, std::size_t width,
                          std::size_t rows, std::size_t columns);
    Element catalogBoards(bool =false);
    Element renderPatterns(std::size_t width,std::size_t,bool);
    Element renderHybridInput();
    Element renderEngines();
    Element renderThreads();
    Element renderInput(std::string title, const ftxui::Component& input, std::string hint);
    void requestExit();
    ClusterBenchmarkMemoryContext clusterBenchmarkMemory() const;
    InputPreflight clusterPatternPreflight() const;
    std::size_t retainedUiPayload() const;
    ExperimentExecution& experiment() const;
    void returnToCluster();
    void exportBenchmark();
    std::string launchExperiment(bool scaling, ExperimentFormConfig config);
    bool showingComparison() const;
    bool showingComparisonSamples() const;
    bool showingComparisonMethod() const;
    bool showingScaling() const;
    bool showingScalingSamples() const;
    bool showingScalingMethod() const;

    // Resolve paragraph heights at the viewport width before yframe computes
    // the selected row's position. Otherwise wrapped paragraphs report stale
    // heights and the frame can keep showing the first screen.
    Element resultViewport(std::vector<Element> rows, Element tabs);
    Element renderScaling(const ExecutionSnapshot& snapshot, bool session);
    Element renderComparison(const ExecutionSnapshot& snapshot, bool session);
    bool showExperimentCompletion(const ExecutionSnapshot& snapshot);

    // Refreshes the cluster run screen twice a second (elapsed time, estimates,
    // node progress) until the run ends; data arriving also refreshes it.
    void startClusterTicker();
    // Same cadence while a benchmark of this computer runs.
    void startLocalTicker();
    Element renderLocalRunScreen(const ExecutionSnapshot& snapshot, bool session);
    Element renderClusterRunScreen(const ExecutionSnapshot& snapshot);
    Element renderExperimentProgress(const ExecutionSnapshot& snapshot, bool session);
    Element renderExperiment(bool session);
    Element renderBenchmarkMenu();
    Element renderBenchmark();

    // Render del modo didactico. Esta vista NO recalcula reglas de
    // Conway; solo muestra la StepTrace capturada por el worker y
    // la revelacion progresiva basada en el reloj de reproduccion.
    bool handleHybridSelection(Event event);
    didactic_view::Blocks mpiLocalBlocks(const mpi::MpiStepTrace& trace,DidacticStage stage,
                                         std::optional<std::size_t> selected) const;
    std::vector<Element> mpiDidacticRows(const didactic_view::Blocks& blocks,int width,int columnOffset=-1,int* selectedLine=nullptr);
    Element renderMPIError(const DidacticFrame& frame);
    Element renderMPIDidactic(std::shared_ptr<const DidacticFrame> snapshot);
    std::string didacticThreadSummary(const DidacticFrame& frame) const;
    Element renderCompactDidactic(std::shared_ptr<const DidacticFrame> snapshot);
    Element allWorkers(const DidacticFrame& frame);
    Element didacticBoards(std::shared_ptr<const DidacticFrame> snapshot, bool paired);
    Element renderDidactic(std::size_t width, std::size_t height, bool compact);

    // Indicador de particion horizontal sobre el panel NEXT. Una
    // barra pequena (un caracter por fila logica) con el color del
    // worker responsable. Se renderiza en una sola linea usando
    // ftxui::hbox.
    Element partitionIndicator(const DidacticFrame& frame);

    // Panel inferior: lista de trabajadores con su id, filas,
    // celdas, duracion medida y barra de progreso.
    Element renderDidacticWorkers(const DidacticFrame& frame, bool colors);
    std::string speedLabel(double s) const;
    std::string footerText() const;

    ftxui::ScreenInteractive& screen_;
    DifferentialOutputBuffer& output_;
    InteractiveState state_;
    std::unique_ptr<ClusterSession> clusterSession_;
    struct ClusterPlayback {
        std::optional<std::uint64_t> ticket;
        std::vector<ClusterMember> members;
        std::optional<mpi::WindowTrace> trace;
        mpi::WindowRequest window{}, requested{};
        std::size_t width{}, height{}, generation{}, population{}, stage{};
        std::string label, error;
        int view{}, previousView{}, scroll{}, pageRows{1}, maxScroll{};
        double speed{1.0};
        bool loading{}, playing{}, restart{}, leaving{};
    } clusterPlayback_;
    ExperimentFormDraft clusterGenerator_{standardExperimentForm(false, 1, false)};
    std::string clusterSetupError_;
    std::array<ftxui::Component, 4> clusterGeneratorFields_;
    ftxui::Component clusterReadyActions_, clusterBenchmarkButton_, clusterBenchmarkForm_;
    ftxui::Component clusterDidacticButton_, clusterCatalogButton_, clusterGenerateButton_, clusterSetupForm_;
    ClusterSettings clusterDraft_;
    std::string clusterInputError_;
    ftxui::Component clusterForm_, clusterButton_, clusterStartButton_;
    std::array<ftxui::Component, 2> clusterFields_;
    bool clusterDefaultsApplied_{};
    ClusterPhase clusterDisplayPhase_{ClusterPhase::Setup};
    int clusterScroll_{}, clusterPageRows_{1};
    std::vector<std::string> mainItems_;
    std::vector<std::string> benchmarkItems_;
    std::vector<std::string> patternItems_;
    std::vector<std::string> patternActionItems_;
    std::vector<std::string> engineItems_;
    std::vector<std::string> threadItems_;
    std::vector<std::string> blockItems_;
    Page configReturn_{Page::Main};
    std::unique_ptr<SimulationSession> normalSession_;
    ui::BoardViewport normalViewport_;
    CudaDidacticController cudaDidactic_;
    ui::BoardViewport cudaViewport_;
    bool cudaDetail_{false},cudaFollow_{true},cudaCoverage_{false};
    std::size_t cudaDetailRow_{};
    std::chrono::steady_clock::time_point cudaPlaybackTickAt_{};
    PatternCatalog catalog_;
    CatalogPreview catalogPreview_;
    Page pathReturnPage_{Page::Main};
    Page destinationAfterPath_{Page::Main};
    std::atomic<unsigned> pendingEvents_{0};
    std::jthread playbackTimer_;
    std::jthread benchmarkCompletionTimer_;
    std::jthread runTicker_;
    std::uint64_t completionPendingId_{},completionDisplayedId_{};
    std::chrono::steady_clock::time_point completionUntil_{};
    std::mutex benchmarkMutex_;
    std::optional<BenchmarkResult> benchmarkResult_;
    std::string benchmarkError_;
    std::thread benchmarkWorker_;
    std::unique_ptr<ExperimentExecution> experiment_, clusterBenchmark_;
    bool clusterBenchmarkMode_{};
    std::atomic<bool> cancelClusterBenchmark_{};
    ClusterBenchmarkLive clusterLive_;
    std::shared_ptr<LocalBenchmarkLive> localLive_;
    MachineMonitor machine_;
    LifeBackdrop life_, stripLife_;
    ExportedResults results_;
    const std::string processor_{processorName()};
    std::atomic<bool> homeVisible_{};
    std::jthread homeTicker_;
    bool clusterCancelAsking_{};
    std::string exportMessage_;
    bool exitWhenExperimentFinishes_{false};
    bool exitRequested_{false};
    int resultRow_{0}, resultRows_{1};
    int comparisonTab_{0};
    bool comparisonSampleDetails_{false};
    bool comparisonMethodDetails_{false};
    int scalingTab_{0};
    bool scalingSampleDetails_{false};
    bool scalingMethodDetails_{false};
    int workerRow_{0};
    bool catalogNext_{false}, catalogDetail_{false};
    int mpiDidacticHelpReturn_=0;
    bool mpiErrorDetails_=false;
    int mpiDidacticView_=0, mpiDidacticRank_=0, mpiDidacticRow_=0, mpiDidacticMaxOffset_=0, mpiDidacticCol_=0;
    std::size_t mpiSelectedRow_=0;
    bool mpiFollowRow_=false;
    int hybridProcesses_=2,hybridThreads_=2;
    std::string hybridProcessesDraft_,hybridThreadsDraft_,hybridInputError_;
    ftxui::Component hybridInput_,hybridProcessesInput_,hybridThreadsInput_;
    std::vector<std::string> didacticEngineItems_{"Secuencial","OpenMP","MPI","MPI + OpenMP","Volver"};
    int didacticEngineSelection_=0;
    ftxui::Component didacticEngineMenu_;
    bool didacticNext_{true}, didacticWorkers_{false};
    std::chrono::steady_clock::time_point didacticTickAt_{};
    int detailRow_{0};
    ui::BoardViewport catalogViewport_, didacticViewport_;
    ftxui::Component comparisonForm_, scalingForm_;
    ftxui::Component mainMenu_;
    ftxui::Component benchmarkMenu_;
    ftxui::Component patternMenu_;
    ftxui::Component patternActionsMenu_;
    ftxui::Component engineMenu_;
    ftxui::Component threadMenu_;
    ftxui::Component blockMenu_;
    ftxui::Component pathInput_;
    ftxui::Component threadInput_;
    ftxui::Component mpiInput_;
    ftxui::Component passiveView_ = ftxui::Renderer([] { return ftxui::text(""); });
    ftxui::Component benchmarkView_ = ftxui::Renderer([] { return ftxui::text(""); });
    ftxui::Component didacticView_ = ftxui::Renderer([] { return ftxui::text(""); });
};

}
