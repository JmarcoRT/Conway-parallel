# Pruebas de entrada, motores, aplicacion y sesion didactica.
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

add_executable(input_tests
    tests/input_tests.cpp
    src/input/input.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
)
target_include_directories(input_tests PRIVATE include)
target_link_libraries(input_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME input_functional
    COMMAND input_tests "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME input_dimension_regressions COMMAND input_tests "${CMAKE_CURRENT_SOURCE_DIR}" --dimension-regressions)

add_executable(next_cell_state_tests
    tests/test_next_cell_state.cpp
    src/core/bs23.cpp
)
target_include_directories(next_cell_state_tests PRIVATE include)
add_test(NAME rule_bs23_per_cell
    COMMAND next_cell_state_tests
)
# Particion horizontal y GameState local: aritmetica pura, no usa MPI.
add_executable(partition_tests
    tests/partition_tests.cpp
    src/mpi/partition.cpp
    src/mpi/local_state.cpp
)
target_include_directories(partition_tests PRIVATE include)
add_test(NAME mpi_partition_unit
    COMMAND partition_tests
)

# Casos de correccion del motor (toad, beacon, pulsar, auto-consistencia
# del criterio de equivalencia): aritmetica pura, no usa OpenMP/MPI.
# game.cpp referencia step_openmp tras S7, asi que este target tambien
# debe enlazar openmp.cpp + OpenMP::OpenMP_CXX.
add_executable(conway_correctness_tests
    tests/conway_correctness_tests.cpp
    src/input/input.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
)
target_include_directories(conway_correctness_tests PRIVATE include)
target_link_libraries(conway_correctness_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME conway_correctness
    COMMAND conway_correctness_tests "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Semana 7: equivalencia OpenMP vs secuencial a traves de conway::Game
# (Engine::OpenMP) con 1, 2, 4 y 8 hilos. Misma firma que el prototipo
# S6 (openmp_vs_sequential) pero usando la API publica de Game.
add_executable(game_engine_tests
    tests/game_engine_tests.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(game_engine_tests PRIVATE include)
target_link_libraries(game_engine_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME game_openmp_vs_sequential
    COMMAND game_engine_tests "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Semana 7: medicion inicial exploratoria (no es el benchmark final).
# El test de CTest solo es un "smoke test" rapido (tablero pequeno); la
# medicion real se ejecuta a mano: ./build/openmp_timing o
# scripts/measure_openmp.sh.
add_executable(openmp_timing
    tests/openmp_timing.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(openmp_timing PRIVATE include)
target_link_libraries(openmp_timing PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME openmp_timing_smoke
    COMMAND openmp_timing --width 64 --height 64 --generations 5 --repeats 1
)

# Semana 7 (continuacion): smoke test del submenu de seleccion de
# motor desde la aplicacion. Verifica navegacion, cambio a OpenMP y
# persistencia entre cargas de patron.
add_test(NAME engine_selection_smoke
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_engine_selection.sh"
            "$<TARGET_FILE:conway>"
)

add_executable(app_runtime_tests
    tests/app_runtime_tests.cpp
    src/app/simulation/thread_config.cpp
    src/app/simulation/pattern_catalog.cpp
    src/app/simulation/pattern_preview.cpp
    src/app/experiments/benchmark.cpp
    src/ui/layout.cpp
    src/ui/simulation_layout.cpp
    src/ui/board_view.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(app_runtime_tests PRIVATE include)
target_link_libraries(app_runtime_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME app_runtime
    COMMAND app_runtime_tests
)
set_tests_properties(app_runtime PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_test(NAME app_runtime_thread_limit
    COMMAND app_runtime_tests --thread-limit-one
)
set_tests_properties(app_runtime_thread_limit PROPERTIES
    ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=1"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME app_functional_smoke
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_app_functional.sh"
            "$<TARGET_FILE:conway>"
)
set_tests_properties(app_functional_smoke PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_executable(openmp_vs_sequential
    tests/openmp_vs_sequential.cpp
    src/core/engines/openmp.cpp
    src/core/engines/sequential.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(openmp_vs_sequential PRIVATE include)
target_link_libraries(openmp_vs_sequential PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME openmp_vs_sequential
    COMMAND openmp_vs_sequential "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Tests de la instrumentación opcional de motores (StepTrace / WorkerRecord
# / StepTraceSink). Cubre: equivalencia con/sin sink, cobertura sin
# solapes, sinks concurrentes, no residual, height == 0, hilos ociosos.
add_executable(step_trace_tests
    tests/step_trace_tests.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(step_trace_tests PRIVATE include)
target_link_libraries(step_trace_tests PRIVATE OpenMP::OpenMP_CXX)
add_test(NAME step_trace
    COMMAND step_trace_tests "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Tests del controlador de visualizacion didactica. Cubre equivalencia
# con el motor, reproduccion, play/pause, velocidad, cobertura y
# navegacion entre generaciones. No usa FTXUI.
add_executable(didactic_session_tests
    tests/didactic_session_tests.cpp
    src/app/didactic/didactic_session.cpp
    src/core/game.cpp
    src/core/engines/sequential.cpp
    src/core/engines/openmp.cpp
    src/core/bs23.cpp
    src/input/input.cpp
)
target_include_directories(didactic_session_tests PRIVATE include)
target_link_libraries(didactic_session_tests PRIVATE OpenMP::OpenMP_CXX conway_simulation)
add_test(NAME didactic_session
    COMMAND didactic_session_tests "${CMAKE_CURRENT_SOURCE_DIR}"
)
set_tests_properties(didactic_session PROPERTIES TIMEOUT 20 ENVIRONMENT "OMP_DYNAMIC=FALSE;OMP_THREAD_LIMIT=8")
add_executable(didactic_mpi_tests tests/didactic_mpi_tests.cpp src/app/didactic/didactic_session.cpp)
target_link_libraries(didactic_mpi_tests PRIVATE conway_experiments conway_simulation)
add_dependencies(didactic_mpi_tests conway_mpi_worker mpi_trace_failure_worker)
add_test(NAME didactic_mpi COMMAND didactic_mpi_tests "${MPIEXEC_EXECUTABLE}"
    $<TARGET_FILE:conway_mpi_worker> $<TARGET_FILE:mpi_trace_failure_worker>)
set_tests_properties(didactic_mpi PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 4)
add_executable(didactic_hybrid_tests tests/didactic_hybrid_tests.cpp src/app/didactic/didactic_session.cpp)
target_link_libraries(didactic_hybrid_tests PRIVATE conway_experiments conway_simulation)
add_dependencies(didactic_hybrid_tests conway_mpi_worker)
add_test(NAME didactic_hybrid COMMAND didactic_hybrid_tests "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker>)
set_tests_properties(didactic_hybrid PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 4
    ENVIRONMENT "OMP_THREAD_LIMIT=2")
