# Pruebas de vistas de resultados, experimentos y entradas generadas.
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

add_executable(experimental_study_view_tests tests/experimental_study_view_tests.cpp
    src/app/tui/experimental_study_view.cpp src/app/tui/comparison_view.cpp src/app/tui/scaling_view.cpp src/app/tui/table_format.cpp)
target_include_directories(experimental_study_view_tests PRIVATE include)
target_link_libraries(experimental_study_view_tests PRIVATE conway_experiments ftxui::dom ftxui::screen)
add_test(NAME experimental_study_view COMMAND experimental_study_view_tests)

add_executable(scaling_view_tests tests/scaling_view_tests.cpp src/app/tui/scaling_view.cpp src/app/tui/experimental_study_view.cpp src/app/tui/table_format.cpp)
target_include_directories(scaling_view_tests PRIVATE include)
target_link_libraries(scaling_view_tests PRIVATE conway_experiments ftxui::dom ftxui::screen)
add_test(NAME scaling_view COMMAND scaling_view_tests)
add_executable(comparison_view_tests tests/comparison_view_tests.cpp src/app/tui/comparison_view.cpp src/app/tui/experimental_study_view.cpp src/app/tui/table_format.cpp)
target_include_directories(comparison_view_tests PRIVATE include)
target_link_libraries(comparison_view_tests PRIVATE conway_experiments ftxui::dom ftxui::screen)
add_test(NAME comparison_view COMMAND comparison_view_tests)
add_executable(experiment_execution_tests tests/experiment_execution_tests.cpp src/app/experiments/experiment_execution.cpp src/app/experiments/experiment_form.cpp)
target_include_directories(experiment_execution_tests PRIVATE include)
target_link_libraries(experiment_execution_tests PRIVATE conway_experiment_export conway_generated_input)
add_test(NAME experiment_execution COMMAND experiment_execution_tests)
set_tests_properties(experiment_execution PROPERTIES ENVIRONMENT "OMP_THREAD_LIMIT=2" TIMEOUT 30)
add_executable(experiment_form_tests tests/experiment_form_tests.cpp src/app/experiments/experiment_form.cpp)
target_include_directories(experiment_form_tests PRIVATE include)
target_link_libraries(experiment_form_tests PRIVATE conway_mpi_protocol)
add_test(NAME experiment_form COMMAND experiment_form_tests)

add_executable(experiment_csv_tests tests/experiment_csv_tests.cpp src/input/input.cpp)
target_link_libraries(experiment_csv_tests PRIVATE conway_experiment_export conway_generated_input)
add_test(NAME experiment_csv COMMAND experiment_csv_tests "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(experiment_csv PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")

add_executable(scaling_study_tests tests/scaling_study_tests.cpp src/input/input.cpp)
target_link_libraries(scaling_study_tests PRIVATE conway_experiments conway_generated_input)
add_test(NAME scaling_study COMMAND scaling_study_tests "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(scaling_study PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")
add_test(NAME scaling_study_thread_limit
    COMMAND scaling_study_tests "${CMAKE_CURRENT_SOURCE_DIR}" --thread-limit-one)
set_tests_properties(scaling_study_thread_limit PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=1")

add_executable(experiment_runner_tests tests/experiment_runner_tests.cpp src/input/input.cpp)
target_link_libraries(experiment_runner_tests PRIVATE conway_experiments conway_generated_input)
add_test(NAME experiment_runner COMMAND experiment_runner_tests "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(experiment_runner PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")
add_test(NAME experiment_runner_thread_limit
    COMMAND experiment_runner_tests "${CMAKE_CURRENT_SOURCE_DIR}" --thread-limit-one)
set_tests_properties(experiment_runner_thread_limit PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=1")

add_executable(benchmark_statistics_tests
    tests/benchmark_statistics_tests.cpp
    src/app/experiments/benchmark.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
)
target_include_directories(benchmark_statistics_tests PRIVATE include)
target_link_libraries(benchmark_statistics_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME benchmark_statistics COMMAND benchmark_statistics_tests)

add_executable(generated_input_tests
    tests/generated_input_tests.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
)
target_link_libraries(generated_input_tests PRIVATE conway_generated_input OpenMP::OpenMP_CXX)
add_test(NAME generated_input COMMAND generated_input_tests)
set_tests_properties(generated_input PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")
