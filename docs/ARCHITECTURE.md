# Arquitectura

Conway Parallel separa las reglas del juego, los motores de ejecución, los servicios de
la aplicación y la presentación. El [README principal](../README.md) reúne el resto de
las guías.

## Estructura del código

| Ruta | Responsabilidad |
|---|---|
| `src/input/` | Lectura, validación y generación determinista de tableros |
| `src/core/` | `GameState`, `Game`, regla B3/S23 y motores Secuencial, OpenMP, MPI y CUDA |
| `src/mpi/` | Partición por filas, protocolo, cliente y trabajador MPI local |
| `src/app/console/` | Menú de texto para ejecuciones sin terminal interactiva |
| `src/app/tui/` | Interfaz FTXUI: pantallas, navegación, eventos y vistas |
| `src/app/simulation/` | Sesión de simulación, catálogo de patrones y recursos |
| `src/app/didactic/` | Sesiones de visualización didáctica |
| `src/app/experiments/` | Comparación, escalabilidad, formularios y exportación CSV |
| `src/app/cluster/` | Control del clúster desde la aplicación |
| `src/cluster/` | `conway_cluster`: programa MPI que corre en los nodos |
| `src/ui/` | Renderizado de tableros, layout, tema y demos |
| `scripts/cluster/` | `cluster.py` y el paquete `clusterlib`: red, lobby y coordinación |
| `cmake/` | Módulos de compilación; las pruebas se definen en `cmake/tests/` |

Las cabeceras públicas están en `include/`, con las mismas carpetas que `src/`. Las
cabeceras privadas de un módulo permanecen en `src/`, junto a su implementación.

## Dependencias

- La interfaz no contiene reglas B3/S23.
- Los experimentos y las sesiones no dependen de FTXUI.
- `GameState` y la regla no dependen de OpenMP, MPI ni CUDA.
- La aplicación no ejecuta MPI en su propio proceso: usa trabajadores externos.

`src/main.cpp` llama a `app::run()`, que abre FTXUI cuando la entrada y la salida son una
terminal y usa el menú de texto en caso contrario.

## Estado y reglas

`loadInput()` lee alto, ancho y filas binarias. `InputData` contiene solo el tablero
lógico por filas. `validated_dimensions.hpp` comprueba dimensiones y capacidad antes de
reservar, y `Game` exige la cantidad exacta de células con valores 0 o 1.
`generateInput()` genera tableros reproducibles a partir de dimensiones, densidad y
semilla.

`GameState` guarda ancho, alto, `stride = ancho + 2`, dos buffers con halo, generación y
población. El halo exterior vale cero: el borde es muerto y fijo. Cada generación lee
`current`, escribe `next` e intercambia los buffers una sola vez al terminar.

`next_cell_state()` aplica B3/S23 y es la única implementación de la regla; CPU y GPU la
comparten mediante `core/detail/bs23_rule.hpp`.

## Motores

| Motor | Implementación | Paralelismo |
|---|---|---|
| Secuencial | `core::step_sequential` | Referencia de corrección |
| OpenMP | `core::step_openmp` | Filas repartidas entre hilos |
| MPI | `core::step_mpi` | Franjas de filas con intercambio de halos |
| MPI + OpenMP | `core::step_mpi_openmp` | Franjas MPI recorridas por varios hilos |
| Benchmark del clúster | `core::run_mpi_bit_batch` | MPI + OpenMP con 64 celdas por operación (`core::BitState`) |
| CUDA | `core::CudaBackend` | Bloques de hilos en GPU |

`Game::step()` despacha Secuencial, OpenMP y CUDA. MPI pertenece a `SimulationSession`;
un `Game` local nunca posee un comunicador. El modo híbrido se configura con los hilos
por proceso en la visualización didáctica y en los experimentos. Los detalles del motor
GPU están en [CUDA.md](CUDA.md).

## MPI local

`mpi::Client` lanza `conway_mpi_worker` por sesión y se comunica con el rank 0 mediante
un socket Unix. El rank 0 valida cada petición antes de difundirla, de modo que una
petición inválida no deja procesos detenidos dentro de una operación colectiva.

## Clúster

```text
Aplicación (src/app/cluster)
    └── cluster.py + clusterlib   lobby, red y coordinación entre equipos
            └── conway_cluster    grupo MPI entre los nodos (src/cluster)
```

- `ClusterSession` es la interfaz pública. Su supervisor ejecuta `cluster.py`, traduce
  sus mensajes a `ClusterState` y envía las operaciones pendientes.
- `clusterlib` forma el grupo mediante un lobby HTTP, prepara la conexión MPI y vigila el
  progreso de cada nodo.
- `conway_cluster` reparte el tablero por filas, ejecuta la visualización didáctica y el
  benchmark distribuido con halos de varias filas, y reúne el resultado.

El uso y la red están en la [guía del clúster](CLUSTER.md).

## Sesiones

`SimulationSession` mantiene la entrada inicial, el último estado confirmado, el motor y
la reproducción. El reinicio restaura la entrada inicial y pausa.

`DidacticController` prepara los estados anterior y posterior de una generación y su
traza en un hilo de trabajo; la interfaz reproduce las etapas con un reloj propio. CUDA
tiene su propio controlador, `CudaDidacticController`.

## Medición

- `runBenchmark()`: serie secuencial seguida de OpenMP, con calentamiento por motor.
- `runExperiment()`: comparación de motores con rondas alternadas.
- `runScalingStudy()`: varias configuraciones de un motor contra una referencia
  secuencial compartida.

El tiempo medido cubre el lote de generaciones. La preparación de la entrada, la
verificación contra la referencia, las estadísticas y la presentación quedan fuera. Se
conservan los tiempos originales; speedup usa medianas y la eficiencia, el número de
hilos o procesos realmente usado.

`ExperimentExecution` congela la solicitud y ejecuta en un hilo persistente. Las vistas
consumen los resultados sin recalcularlos. La exportación produce `samples.csv`,
`summary.csv` y `metadata.csv`; está disponible por API.

## Interfaz

`InteractiveApp` está declarada en `src/app/tui/interactive_app.hpp` y su implementación
se reparte por pantalla. `DifferentialOutputBuffer` reescribe únicamente las filas que
cambian. Los controles están en [UI.md](UI.md).

## Contratos

Una sola representación del tablero, una sola regla, validación antes de reservar
memoria y sincronización antes de intercambiar buffers. Los motores y los intervalos
medidos no hacen renderizado ni entrada y salida. El entorno soportado es Linux o WSL2.
