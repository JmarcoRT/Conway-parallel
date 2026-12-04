cmake_minimum_required(VERSION 3.20)

project(conway_parallel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Benchmarks compare engines: an unset build type means -O0 and invalid timings.
# FORCE also repairs existing caches that stored an empty CMAKE_BUILD_TYPE.
get_property(CONWAY_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT CONWAY_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    message(STATUS "CMAKE_BUILD_TYPE no definido: se usa Release")
endif()

# Pure launch geometry remains usable in CPU-only builds, without CUDA headers.
add_library(conway_cuda_launch STATIC src/core/cuda_launch.cpp)
target_include_directories(conway_cuda_launch PUBLIC include)

include(FetchContent)

set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS_FUZZER OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG cdf28903a7781f97ba94d30b79c3a4b0c97ccce7
    GIT_SHALLOW FALSE
)
FetchContent_MakeAvailable(ftxui)

find_package(OpenMP REQUIRED)
find_package(MPI REQUIRED COMPONENTS CXX)
include(CheckCXXSymbolExists)
set(CMAKE_REQUIRED_LIBRARIES MPI::MPI_CXX)
check_cxx_symbol_exists(MPICH_NAME "mpi.h" CONWAY_MPI_USES_HYDRA)
unset(CMAKE_REQUIRED_LIBRARIES)


# Standalone reproducible input module: standard C++ only, no engine or UI.
add_library(conway_generated_input STATIC src/input/generated_input.cpp)
target_include_directories(conway_generated_input PUBLIC include)

# Experimental runner is independent of FTXUI; MPI executes in an external worker.
add_library(conway_experiments STATIC
    src/app/experiments/scaling_study.cpp
    src/app/experiments/experimental_study.cpp
    src/app/experiments/cuda_benchmark.cpp
    src/app/experiments/experiment_runner.cpp
    src/app/experiments/benchmark.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/engines/bits.cpp
    src/core/bs23.cpp
)
target_include_directories(conway_experiments PUBLIC include)
target_link_libraries(conway_experiments PUBLIC OpenMP::OpenMP_CXX conway_mpi_client)
target_compile_definitions(conway_experiments PRIVATE CONWAY_EXPERIMENT_MPI_LAUNCHER="${MPIEXEC_EXECUTABLE}")

# Snapshot generated compile commands and Git only in a controlled build step.
set(experiment_snapshot_multi_config FALSE)
if(CMAKE_CONFIGURATION_TYPES)
    set(experiment_snapshot_multi_config TRUE)
endif()
add_custom_target(experiment_build_snapshot
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DCOMPILER_ID=${CMAKE_CXX_COMPILER_ID}"
        "-DCOMPILER_VERSION=${CMAKE_CXX_COMPILER_VERSION}"
        "-DCOMPILER_PATH=${CMAKE_CXX_COMPILER}"
        "-DCONFIG=$<CONFIG>"
        "-DMULTI_CONFIG=${experiment_snapshot_multi_config}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CaptureExperimentBuild.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/experiment_build_info.hpp"
    VERBATIM)
add_library(conway_experiment_export STATIC
    src/app/experiments/experiment_metadata.cpp
    src/app/experiments/experiment_csv.cpp)
add_dependencies(conway_experiment_export experiment_build_snapshot)
target_include_directories(conway_experiment_export PUBLIC include
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(conway_experiment_export PRIVATE CONWAY_CAPTURED_BUILD_INFO=1)
target_link_libraries(conway_experiment_export PUBLIC conway_experiments)

set(CONWAY_CLUSTER_SESSION_SOURCES
    src/app/cluster/cluster_session.cpp
    src/app/cluster/messages.cpp
    src/app/cluster/process.cpp
    src/app/cluster/protocol.cpp
    src/app/cluster/supervisor.cpp)

# Ejecutable principal del proyecto
add_executable(conway
    src/main.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
    src/ui/layout.cpp
    src/ui/menu.cpp
    src/app/console/app.cpp
    src/app/console/controls.cpp
    ${CONWAY_CLUSTER_SESSION_SOURCES}
    src/app/cluster/cluster_benchmark.cpp
    src/app/cluster/giant_benchmark.cpp
    src/input/row_generator.cpp
    src/app/simulation/thread_config.cpp
    src/app/simulation/pattern_catalog.cpp
    src/app/simulation/pattern_preview.cpp
    src/app/didactic/didactic_session.cpp
    src/app/tui/ftxui_app.cpp
    src/app/tui/board_elements.cpp
    src/app/tui/chrome.cpp
    src/app/tui/differential_output.cpp
    src/app/tui/result_text.cpp
    src/app/tui/interactive_app.cpp
    src/app/tui/navigation.cpp
    src/app/tui/events.cpp
    src/app/tui/didactic_screen.cpp
    src/app/tui/engine_screen.cpp
    src/app/tui/catalog_screen.cpp
    src/app/tui/experiment_screen.cpp
    src/app/tui/local_run_view.cpp
    src/app/tui/home_screen.cpp
    src/app/tui/home_view.cpp
    src/app/tui/cluster_screen.cpp
    src/app/tui/cluster_didactic_screen.cpp
    src/app/experiments/experiment_execution.cpp
    src/app/tui/comparison_view.cpp
    src/app/tui/experimental_study_view.cpp
    src/app/tui/scaling_view.cpp
    src/app/tui/table_format.cpp
    src/app/experiments/experiment_form.cpp
    src/app/tui/experiment_form_view.cpp
    src/app/experiments/benchmark.cpp
    src/ui/board_view.cpp
    src/ui/simulation_layout.cpp
    src/ui/theme.cpp
    src/app/tui/cluster_run_view.cpp
)

target_include_directories(conway PRIVATE include)
set_source_files_properties(src/app/cluster/cluster_session.cpp PROPERTIES
    COMPILE_DEFINITIONS "CONWAY_CLUSTER_SCRIPT=\"${CMAKE_CURRENT_SOURCE_DIR}/scripts/cluster/cluster.py\"")

target_link_libraries(conway PRIVATE
    conway_experiment_export conway_generated_input
    OpenMP::OpenMP_CXX
    MPI::MPI_CXX
    ftxui::component
    ftxui::dom
    ftxui::screen
)

# Prototipo MPI aislado (Semana 6): procesos + reparto horizontal de filas.
# Ejecutar con: mpirun -np P ./mpi_partition_prototype
# Portable protocol/capture contract shared by client and worker (no MPI runtime).
add_library(conway_mpi_protocol STATIC src/mpi/protocol.cpp src/mpi/step_trace.cpp src/mpi/window_trace.cpp src/mpi/partition.cpp)
target_include_directories(conway_mpi_protocol PUBLIC include)
add_library(conway_mpi STATIC
    src/core/engines/mpi.cpp
    src/core/engines/mpi_batch.cpp
    src/core/engines/bits.cpp
    src/core/engines/openmp.cpp
    src/core/engines/sequential.cpp
    src/core/bs23.cpp
    src/mpi/local_state.cpp)
target_include_directories(conway_mpi PUBLIC include)
target_link_libraries(conway_mpi PUBLIC MPI::MPI_CXX conway_mpi_protocol PRIVATE OpenMP::OpenMP_CXX)

add_library(conway_mpi_client STATIC src/mpi/client.cpp)
target_link_libraries(conway_mpi_client PUBLIC conway_mpi_protocol)
target_include_directories(conway_mpi_client PUBLIC include)
if(CONWAY_MPI_USES_HYDRA)
    target_compile_definitions(conway_mpi_client PRIVATE CONWAY_MPI_USES_HYDRA)
endif()
add_library(conway_simulation STATIC src/app/simulation/simulation.cpp)
target_include_directories(conway_simulation PUBLIC include)
target_link_libraries(conway_simulation PUBLIC conway_mpi_client OpenMP::OpenMP_CXX conway_cuda_ui)
target_compile_definitions(conway_simulation PRIVATE CONWAY_MPI_LAUNCHER="${MPIEXEC_EXECUTABLE}")
target_link_libraries(conway PRIVATE conway_simulation)

add_executable(conway_mpi_worker src/mpi/worker.cpp)
target_link_libraries(conway_mpi_worker PRIVATE conway_mpi OpenMP::OpenMP_CXX)

add_executable(mpi_partition_prototype
    src/mpi/partition_prototype.cpp
    src/input/input.cpp
)
target_include_directories(mpi_partition_prototype PRIVATE include)
target_link_libraries(mpi_partition_prototype PRIVATE conway_mpi OpenMP::OpenMP_CXX)

add_executable(conway_cluster
    src/cluster/main.cpp
    src/cluster/options.cpp
    src/cluster/group.cpp
    src/cluster/session.cpp
    src/cluster/self_check.cpp
    src/cluster/capacity.cpp
    src/cluster/cluster_didactic.cpp
    src/cluster/benchmark.cpp
    src/cluster/benchmark_report.cpp
    src/cluster/giant.cpp
    src/input/row_generator.cpp
    src/cluster/progress_reporter.cpp
    src/cluster/settings.cpp
    src/cluster/transfer.cpp
    src/cluster/window_capture.cpp
    src/input/input.cpp
)
target_include_directories(conway_cluster PRIVATE include)
target_link_libraries(conway_cluster PRIVATE conway_mpi OpenMP::OpenMP_CXX)
target_compile_definitions(conway_cluster PRIVATE CONWAY_BUILD_TYPE="$<CONFIG>")


include(CTest)
include(cmake/CudaBackend.cmake)

# CMake accepts ON/TRUE/1 (including JSON preset booleans). The PTY scripts
# have an explicit ON/OFF/HIDDEN protocol, so never forward the cache spelling.
set(conway_cuda_test_mode OFF)
if(CONWAY_ENABLE_CUDA)
    set(conway_cuda_test_mode ON)
endif()

add_library(conway_cuda_ui STATIC src/app/simulation/cuda_info.cpp)
target_include_directories(conway_cuda_ui PUBLIC include)
target_link_libraries(conway_cuda_ui PUBLIC conway_cuda_launch)
if(CONWAY_ENABLE_CUDA)
    target_link_libraries(conway_cuda_ui PRIVATE conway_cuda)
endif()
if(TARGET cuda_failure_tests)
    target_link_libraries(cuda_failure_tests PRIVATE conway_simulation)
    add_dependencies(cuda_failure_tests conway_mpi_worker)
endif()

if(BUILD_TESTING)
    set(conway_mpi_test_flags)
    if(NOT CONWAY_MPI_USES_HYDRA)
        set(conway_mpi_test_flags --oversubscribe)
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    include(cmake/tests/ClusterTests.cmake)
    include(cmake/tests/MpiTests.cmake)
    include(cmake/tests/ExperimentTests.cmake)
    include(cmake/tests/CoreTests.cmake)
    include(cmake/tests/FtxuiTests.cmake)
endif()

# Target independiente de demostración para la UI (Semana 5)
add_executable(conway_ui_demo
    src/ui/demo_menu.cpp
    src/ui/layout.cpp
    src/ui/menu.cpp
)

target_include_directories(conway_ui_demo PRIVATE include)

# Vista del tablero (current / next / generacion / leyenda). Semana 5.
add_executable(conway_view_demo
    src/ui/demo_view.cpp
    src/ui/board_view.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(conway_view_demo PRIVATE include)
target_link_libraries(conway_view_demo PRIVATE OpenMP::OpenMP_CXX)

# Layout de simulación (3 paneles: current, next, ejecucion). Semana 6.
# Es un demo con datos mock — no usa conway::Game, por lo que no necesita
# enlazar src/core/ ni los motores. El target es standalone.
add_executable(conway_simulation_demo
    src/ui/demo_simulation.cpp
    src/ui/simulation_layout.cpp
    src/ui/layout.cpp
)
target_include_directories(conway_simulation_demo PRIVATE include)

# All applications/fixtures use the same simulation session and MPI runtime path.
foreach(session_target IN ITEMS app_runtime_tests didactic_layout_tests ftxui_execution_fixture)
    if(TARGET ${session_target})
        target_link_libraries(${session_target} PRIVATE conway_simulation)
    endif()
endforeach()
add_dependencies(conway conway_mpi_worker conway_cluster)

add_library(conway_cuda_didactic STATIC src/app/didactic/cuda_didactic_session.cpp)
target_include_directories(conway_cuda_didactic PUBLIC include)
target_link_libraries(conway_cuda_didactic PUBLIC conway_simulation)
add_library(conway_board_renderer STATIC src/ui/board_renderer.cpp)
target_include_directories(conway_board_renderer PUBLIC include)
target_link_libraries(conway_board_renderer PUBLIC ftxui::dom ftxui::screen)
add_library(conway_cuda_didactic_view STATIC src/ui/cuda_didactic_view.cpp)
target_include_directories(conway_cuda_didactic_view PUBLIC include)
target_link_libraries(conway_cuda_didactic_view PUBLIC conway_cuda_didactic conway_board_renderer)
foreach(cuda_didactic_ui IN ITEMS conway ftxui_execution_fixture ftxui_didactic_fixture didactic_layout_tests)
    if(TARGET ${cuda_didactic_ui})
        target_link_libraries(${cuda_didactic_ui} PRIVATE conway_cuda_didactic_view)
    endif()
endforeach()
if(TARGET cuda_failure_tests)
    target_link_libraries(cuda_failure_tests PRIVATE conway_cuda_didactic_view)
endif()

if(BUILD_TESTING)
    include(cmake/tests/CudaTests.cmake)
endif()

# Every target compiling Game uses the same common geometry and optional backend.
get_property(game_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(game_target IN LISTS game_targets)
    get_target_property(game_sources ${game_target} SOURCES)
    if("src/core/game.cpp" IN_LIST game_sources)
        target_link_libraries(${game_target} PRIVATE conway_cuda_launch)
        if(CONWAY_ENABLE_CUDA)
            target_link_libraries(${game_target} PRIVATE conway_cuda)
        endif()
    endif()
endforeach()

if(BUILD_TESTING AND CONWAY_MPI_USES_HYDRA)
    foreach(mpi_test IN ITEMS experimental_mpi_tests mpi_simulation_tests mpi_trace_tests
            mpi_client_tests didactic_mpi_tests cuda_experiment_tests)
        if(TARGET ${mpi_test})
            target_compile_definitions(${mpi_test} PRIVATE CONWAY_MPI_USES_HYDRA)
        endif()
    endforeach()
endif()
