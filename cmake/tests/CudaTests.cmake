# Pruebas CUDA (las que requieren GPU se omiten en builds solo CPU).
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

if(BUILD_TESTING)
    add_executable(cuda_launch_tests tests/cuda_launch_tests.cpp)
    target_link_libraries(cuda_launch_tests PRIVATE conway_cuda_launch)
    add_test(NAME cuda_launch_geometry COMMAND cuda_launch_tests)
    add_executable(game_cuda_tests tests/game_cuda_tests.cpp
        src/core/game.cpp src/core/engines/sequential.cpp
        src/core/engines/openmp.cpp src/core/bs23.cpp)
    target_include_directories(game_cuda_tests PRIVATE include)
    target_link_libraries(game_cuda_tests PRIVATE OpenMP::OpenMP_CXX)
    add_test(NAME game_cuda_contract COMMAND game_cuda_tests)
    set_tests_properties(game_cuda_contract PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
        RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME game_cuda_unavailable COMMAND game_cuda_tests --unavailable)
    set_tests_properties(game_cuda_unavailable PROPERTIES ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1")
endif()

if(BUILD_TESTING)
    add_executable(cuda_ui_session_tests tests/cuda_ui_session_tests.cpp
        src/core/game.cpp src/core/engines/sequential.cpp
        src/core/engines/openmp.cpp src/core/bs23.cpp)
    target_link_libraries(cuda_ui_session_tests PRIVATE conway_simulation)
    add_test(NAME cuda_ui_session COMMAND cuda_ui_session_tests)
    set_tests_properties(cuda_ui_session PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME cuda_ui_unavailable COMMAND cuda_ui_session_tests --unavailable)
    set_tests_properties(cuda_ui_unavailable PROPERTIES TIMEOUT 30 ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1;OMP_NUM_THREADS=2")
    add_test(NAME cuda_ui_flows COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_ui.py" $<TARGET_FILE:conway>
        $<TARGET_FILE:cuda_ui_session_tests> "${conway_cuda_test_mode}" "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(cuda_ui_flows PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    if(CONWAY_ENABLE_CUDA)
        add_test(NAME cuda_ui_absent_flows COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_ui.py" $<TARGET_FILE:conway>
            $<TARGET_FILE:cuda_ui_session_tests> HIDDEN "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(cuda_ui_absent_flows PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
            ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1;OMP_NUM_THREADS=2")
    endif()
endif()

if(BUILD_TESTING)
    add_executable(cuda_didactic_model_tests tests/cuda_didactic_model_tests.cpp
        src/core/game.cpp src/core/engines/sequential.cpp src/core/engines/openmp.cpp src/core/bs23.cpp)
    target_link_libraries(cuda_didactic_model_tests PRIVATE conway_cuda_didactic)
    add_test(NAME cuda_didactic_model COMMAND cuda_didactic_model_tests)
    add_executable(cuda_didactic_integration_tests tests/cuda_didactic_integration_tests.cpp
        src/core/game.cpp src/core/engines/sequential.cpp src/core/engines/openmp.cpp src/core/bs23.cpp)
    target_link_libraries(cuda_didactic_integration_tests PRIVATE conway_cuda_didactic_view)
    add_test(NAME cuda_didactic_integration COMMAND cuda_didactic_integration_tests)
    set_tests_properties(cuda_didactic_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
        RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME cuda_didactic_pty COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_didactic.py" $<TARGET_FILE:conway>
        $<TARGET_FILE:cuda_ui_session_tests> "${conway_cuda_test_mode}" "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(cuda_didactic_pty PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
        RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    if(CONWAY_ENABLE_CUDA)
        add_test(NAME cuda_didactic_absent_pty COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_didactic.py" $<TARGET_FILE:conway>
            $<TARGET_FILE:cuda_ui_session_tests> HIDDEN "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(cuda_didactic_absent_pty PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE
            ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1;OMP_NUM_THREADS=2")
    endif()
endif()

if(BUILD_TESTING)
    add_executable(board_renderer_tests tests/board_renderer_tests.cpp
        src/core/game.cpp src/core/engines/sequential.cpp src/core/engines/openmp.cpp src/core/bs23.cpp)
    target_link_libraries(board_renderer_tests PRIVATE conway_cuda_didactic_view)
    add_test(NAME board_renderer_layout COMMAND board_renderer_tests)
    add_test(NAME cuda_board_visual_pty COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_board_visual.py" $<TARGET_FILE:conway>
        $<TARGET_FILE:cuda_ui_session_tests> "${conway_cuda_test_mode}" "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(cuda_board_visual_pty PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
        RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
endif()

if(BUILD_TESTING)
    add_executable(cuda_experiment_tests tests/cuda_experiment_tests.cpp src/app/experiments/experiment_form.cpp)
    target_link_libraries(cuda_experiment_tests PRIVATE conway_experiment_export conway_cuda_ui)
    add_dependencies(cuda_experiment_tests conway_mpi_worker)
    add_test(NAME cuda_experimental_study COMMAND cuda_experiment_tests "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker>)
    set_tests_properties(cuda_experimental_study PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME cuda_benchmark_ui_pty COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_benchmark_ui.py" $<TARGET_FILE:conway>
        $<TARGET_FILE:cuda_ui_session_tests> "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(cuda_benchmark_ui_pty PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME cuda_experimental_csv COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cuda_benchmark_csv.py" $<TARGET_FILE:cuda_experiment_tests>
        "${MPIEXEC_EXECUTABLE}" $<TARGET_FILE:conway_mpi_worker>)
    set_tests_properties(cuda_experimental_csv PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE ENVIRONMENT "OMP_NUM_THREADS=2")
    add_test(NAME cuda_experimental_unavailable COMMAND cuda_experiment_tests --unavailable)
    set_tests_properties(cuda_experimental_unavailable PROPERTIES TIMEOUT 30 ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1;OMP_NUM_THREADS=2")
    if(CONWAY_ENABLE_CUDA)
        add_executable(cuda_batch_tests tests/cuda_batch_tests.cpp src/core/game.cpp
            src/core/engines/sequential.cpp src/core/engines/openmp.cpp src/core/bs23.cpp)
        target_link_libraries(cuda_batch_tests PRIVATE conway_cuda OpenMP::OpenMP_CXX CUDA::cudart)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_compile_definitions(cuda_batch_tests PRIVATE CONWAY_CUDA_BATCH_WRAP=1)
            foreach(api IN ITEMS cudaMalloc cudaMemcpyAsync cudaEventRecord cudaEventDestroy)
                target_link_options(cuda_batch_tests PRIVATE "LINKER:--wrap=${api}")
            endforeach()
        endif()
        add_test(NAME cuda_resident_batch COMMAND cuda_batch_tests)
        set_tests_properties(cuda_resident_batch PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE)
    endif()
endif()
