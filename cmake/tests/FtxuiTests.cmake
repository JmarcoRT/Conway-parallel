# Pruebas de la interfaz FTXUI y sus fixtures.
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

# Compila los helpers reales de FTXUI para comprobar coordenadas renderizadas.
get_target_property(didactic_layout_sources conway SOURCES)
list(REMOVE_ITEM didactic_layout_sources src/main.cpp src/app/tui/ftxui_app.cpp)
add_executable(didactic_layout_tests tests/didactic_layout_tests.cpp ${didactic_layout_sources})
target_include_directories(didactic_layout_tests PRIVATE include)
target_link_libraries(didactic_layout_tests PRIVATE conway_experiment_export conway_generated_input OpenMP::OpenMP_CXX MPI::MPI_CXX
    ftxui::component ftxui::dom ftxui::screen)
add_test(NAME didactic_layout COMMAND didactic_layout_tests "${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(ftxui_execution_fixture tests/ftxui_execution_fixture.cpp ${didactic_layout_sources})
target_include_directories(ftxui_execution_fixture PRIVATE include)
target_link_libraries(ftxui_execution_fixture PRIVATE conway_experiment_export conway_generated_input
    OpenMP::OpenMP_CXX MPI::MPI_CXX ftxui::component ftxui::dom ftxui::screen)
add_executable(ftxui_didactic_fixture tests/ftxui_didactic_fixture.cpp ${didactic_layout_sources})
target_include_directories(ftxui_didactic_fixture PRIVATE include)
target_link_libraries(ftxui_didactic_fixture PRIVATE conway_experiment_export conway_generated_input conway_simulation
    OpenMP::OpenMP_CXX MPI::MPI_CXX ftxui::component ftxui::dom ftxui::screen)
add_dependencies(ftxui_didactic_fixture conway_mpi_worker)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME ftxui_didactic_controller_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_didactic_controller.py" $<TARGET_FILE:conway>
    $<TARGET_FILE:ftxui_didactic_fixture> "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(ftxui_didactic_controller_pty PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
add_test(NAME ftxui_didactic_mpi_views_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_didactic_mpi_views.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(ftxui_didactic_mpi_views_pty PROPERTIES TIMEOUT 100 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
add_test(NAME ftxui_didactic_hybrid_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_didactic_hybrid.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(ftxui_didactic_hybrid_pty PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE PROCESSORS 2)

add_test(NAME catalog_preview_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_catalog_preview.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(catalog_preview_pty PROPERTIES TIMEOUT 160 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
add_test(NAME text_catalog_preview COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_text_catalog.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(text_catalog_preview PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)

add_test(NAME experiment_csv_roundtrip
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experiment_csv.py"
            "$<TARGET_FILE:experiment_csv_tests>" "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(experiment_csv_roundtrip PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")
add_executable(cluster_run_view_tests tests/cluster_run_view_tests.cpp src/app/tui/cluster_run_view.cpp src/ui/theme.cpp
    ${CONWAY_CLUSTER_SESSION_SOURCES} src/input/input.cpp)
target_include_directories(cluster_run_view_tests PRIVATE include)
target_link_libraries(cluster_run_view_tests PRIVATE conway_generated_input conway_mpi_protocol ftxui::dom ftxui::screen)
add_test(NAME cluster_run_view COMMAND cluster_run_view_tests)
add_executable(responsive_layout_tests tests/responsive_layout_tests.cpp)
target_include_directories(responsive_layout_tests PRIVATE include)
target_compile_options(responsive_layout_tests PRIVATE -UNDEBUG)
add_test(NAME responsive_layout COMMAND responsive_layout_tests)
add_test(NAME ftxui_accessibility_pty
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_accessibility.py"
            "$<TARGET_FILE:conway>")
set_tests_properties(ftxui_accessibility_pty PROPERTIES TIMEOUT 150)
add_test(NAME ftxui_responsive_pty
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_responsive.py"
            "$<TARGET_FILE:conway>")
set_tests_properties(ftxui_responsive_pty PROPERTIES TIMEOUT 150)
add_test(NAME ftxui_header_pty
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_header.py"
            "$<TARGET_FILE:conway>")
set_tests_properties(ftxui_header_pty PROPERTIES TIMEOUT 150)
add_test(NAME ftxui_menu_pty
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_menu.py"
            "$<TARGET_FILE:conway>")
set_tests_properties(ftxui_menu_pty PROPERTIES TIMEOUT 60)
add_test(NAME ftxui_result_scroll_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_result_scroll.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(ftxui_result_scroll_pty PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
add_test(NAME ftxui_experimental_mpi_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_experimental_mpi.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(ftxui_experimental_mpi_pty PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE)
add_test(NAME ftxui_mpi_openmp_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_experimental_mpi.py" $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}" --hybrid)
set_tests_properties(ftxui_mpi_openmp_pty PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE PROCESSORS 4)
add_test(NAME ftxui_benchmark_pty
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_benchmark.py"
            "$<TARGET_FILE:conway>" "$<TARGET_FILE:ftxui_execution_fixture>")
set_tests_properties(ftxui_benchmark_pty PROPERTIES TIMEOUT 150)
