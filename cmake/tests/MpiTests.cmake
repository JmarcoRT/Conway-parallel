# Pruebas MPI: motor, cliente, trazas y evolucion.
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

add_test(NAME mpi_error_message_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mpi_error_message.py"
    $<TARGET_FILE:conway> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(mpi_error_message_pty PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)

add_executable(experimental_review_tests tests/experimental_review_tests.cpp src/app/experiments/experiment_execution.cpp)
target_link_libraries(experimental_review_tests PRIVATE conway_experiment_export conway_generated_input)
add_test(NAME experimental_review COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experimental_review_csv.py" $<TARGET_FILE:experimental_review_tests>)
set_tests_properties(experimental_review PROPERTIES TIMEOUT 15)

add_test(NAME experimental_visualization_guard_pty COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experimental_visualization_guard.py"
    $<TARGET_FILE:ftxui_didactic_fixture> "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(experimental_visualization_guard_pty PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")

add_executable(experimental_mpi_tests tests/experimental_mpi_tests.cpp src/app/experiments/experiment_execution.cpp)
target_link_libraries(experimental_mpi_tests PRIVATE conway_experiment_export conway_generated_input)
add_dependencies(experimental_mpi_tests conway_mpi_worker)
add_test(NAME experimental_mpi COMMAND experimental_mpi_tests "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker>
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/mpi_exclusive_launcher.py")
set_tests_properties(experimental_mpi PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 4
    ENVIRONMENT "OMP_NUM_THREADS=2;OMP_DYNAMIC=FALSE")
add_executable(mpi_batch_metrics_tests tests/mpi_batch_metrics_tests.cpp)
target_link_libraries(mpi_batch_metrics_tests PRIVATE conway_mpi)
add_test(NAME mpi_batch_metrics COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 4
    ${MPIEXEC_PREFLAGS} ${conway_mpi_test_flags} $<TARGET_FILE:mpi_batch_metrics_tests> ${MPIEXEC_POSTFLAGS})
set_tests_properties(mpi_batch_metrics PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE PROCESSORS 4)

add_executable(mpi_simulation_tests tests/mpi_simulation_tests.cpp
    src/core/game.cpp src/core/engines/sequential.cpp src/core/engines/openmp.cpp src/core/bs23.cpp)
target_link_libraries(mpi_simulation_tests PRIVATE conway_simulation)
add_dependencies(mpi_simulation_tests conway_mpi_worker)
add_test(NAME mpi_simulation COMMAND mpi_simulation_tests "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker>)
set_tests_properties(mpi_simulation PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE PROCESSORS 4
    ENVIRONMENT "OMP_NUM_THREADS=2")
add_executable(mpi_trace_failure_worker src/mpi/worker.cpp)
target_link_libraries(mpi_trace_failure_worker PRIVATE conway_mpi OpenMP::OpenMP_CXX)
target_compile_definitions(mpi_trace_failure_worker PRIVATE CONWAY_MPI_TRACE_FAIL_AFTER_STEP=1)
add_executable(mpi_trace_tests tests/mpi_trace_tests.cpp)
target_link_libraries(mpi_trace_tests PRIVATE conway_mpi_client conway_mpi)
add_dependencies(mpi_trace_tests conway_mpi_worker mpi_trace_failure_worker)
add_test(NAME mpi_trace_client COMMAND mpi_trace_tests "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker> $<TARGET_FILE:mpi_trace_failure_worker>)
set_tests_properties(mpi_trace_client PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 7)
foreach(processes IN ITEMS 1 2 4 7)
    add_test(NAME mpi_trace_engine_${processes} COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${processes}
        ${MPIEXEC_PREFLAGS} ${conway_mpi_test_flags} $<TARGET_FILE:mpi_trace_tests> --engine ${MPIEXEC_POSTFLAGS})
    set_tests_properties(mpi_trace_engine_${processes} PROPERTIES TIMEOUT 20 RUN_SERIAL TRUE PROCESSORS ${processes})
endforeach()
add_executable(mpi_client_tests tests/mpi_client_tests.cpp src/input/input.cpp)
target_link_libraries(mpi_client_tests PRIVATE conway_mpi_client conway_mpi)
add_dependencies(mpi_client_tests conway_mpi_worker)
add_test(NAME mpi_client COMMAND mpi_client_tests "${MPIEXEC_EXECUTABLE}"
    $<TARGET_FILE:conway_mpi_worker> "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(mpi_client PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE PROCESSORS 4)
add_executable(mpi_evolution_tests tests/mpi_evolution_tests.cpp src/input/input.cpp)
target_link_libraries(mpi_evolution_tests PRIVATE conway_mpi)
foreach(processes IN ITEMS 1 2 3 4 7 8)
    add_test(NAME mpi_evolution_${processes}
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${processes}
            ${MPIEXEC_PREFLAGS} ${conway_mpi_test_flags} $<TARGET_FILE:mpi_evolution_tests>
            ${MPIEXEC_POSTFLAGS} "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(mpi_evolution_${processes} PROPERTIES TIMEOUT 45
        PROCESSORS ${processes} RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2;OMP_WAIT_POLICY=passive")
endforeach()
foreach(processes IN ITEMS 1 8)
    add_test(NAME mpi_prototype_evolution_${processes}
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${processes}
            ${MPIEXEC_PREFLAGS} ${conway_mpi_test_flags} $<TARGET_FILE:mpi_partition_prototype>
            ${MPIEXEC_POSTFLAGS} --synthetic 3 5 --steps 30)
    set_tests_properties(mpi_prototype_evolution_${processes} PROPERTIES
        TIMEOUT 45 PROCESSORS ${processes} RUN_SERIAL TRUE)
endforeach()
add_test(NAME mpi_openmp_prototype
    COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
        ${MPIEXEC_PREFLAGS} $<TARGET_FILE:mpi_partition_prototype>
        ${MPIEXEC_POSTFLAGS} "${CMAKE_CURRENT_SOURCE_DIR}/patterns/blinker.txt" --steps 30 --threads 2)
set_tests_properties(mpi_openmp_prototype PROPERTIES TIMEOUT 45 PROCESSORS 4 RUN_SERIAL TRUE)
