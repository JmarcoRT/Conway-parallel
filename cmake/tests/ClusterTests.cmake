# Utilidades PTY y pruebas del cluster.
# Incluido desde el CMakeLists.txt raiz: las rutas siguen siendo relativas a la raiz.

add_test(NAME pty_state_wait COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pty_state_wait.py")
set_tests_properties(pty_state_wait PROPERTIES TIMEOUT 5)
add_test(NAME cluster_zerotier COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cluster_zerotier.py")
set_tests_properties(cluster_zerotier PROPERTIES TIMEOUT 20)
add_test(NAME cluster_lobby COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cluster_lobby.py")
set_tests_properties(cluster_lobby PROPERTIES TIMEOUT 30)
add_test(NAME cluster_netcheck COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cluster_netcheck.py")
set_tests_properties(cluster_netcheck PROPERTIES TIMEOUT 30)
add_test(NAME cluster_progress COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cluster_progress.py")
set_tests_properties(cluster_progress PROPERTIES TIMEOUT 30)

# Exercise independent processes with the same MPICH device as the cluster.
if(EXISTS "${MPI_CXX_HEADER_DIR}/mpi.h")
    file(STRINGS "${MPI_CXX_HEADER_DIR}/mpi.h" conway_mpich
        REGEX "^#define[ \t]+MPICH_VERSION[ \t]")
    if(conway_mpich)
        get_filename_component(conway_mpi_bin "${MPI_CXX_COMPILER}" DIRECTORY)
        execute_process(COMMAND "${conway_mpi_bin}/mpichversion"
            OUTPUT_VARIABLE conway_mpich_version ERROR_QUIET)
    endif()
    if(conway_mpich AND conway_mpich_version MATCHES "MPICH Device:[ \t]+ch4:ofi")
        add_test(NAME ftxui_cluster_loopback COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_cluster.py"
            $<TARGET_FILE:conway> $<TARGET_FILE:conway_cluster> "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME ftxui_cluster_benchmark_loopback COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_cluster_benchmark.py"
            $<TARGET_FILE:conway> $<TARGET_FILE:conway_cluster> "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME ftxui_cluster_run_loopback COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ftxui_cluster_run.py"
            $<TARGET_FILE:conway> $<TARGET_FILE:conway_cluster> "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(ftxui_cluster_run_loopback PROPERTIES TIMEOUT 400 RUN_SERIAL TRUE)
        add_test(NAME cluster_lobby_mpi COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cluster_lobby_mpi.py"
            $<TARGET_FILE:conway_cluster> "${CMAKE_CURRENT_SOURCE_DIR}")
        # Lobby tests wait for heartbeat expiry (12 s) when clients disappear.
        set_tests_properties(ftxui_cluster_loopback ftxui_cluster_benchmark_loopback cluster_lobby_mpi
            PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
        # Its expected row slices are the even split.
        set_tests_properties(ftxui_cluster_loopback PROPERTIES ENVIRONMENT "CONWAY_CLUSTER_BALANCE=0")
    endif()
endif()
