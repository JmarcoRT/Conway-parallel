<h1 align="center">Conway Parallel</h1>

<p align="center">
  Simulación y análisis del Juego de la Vida de Conway mediante programación paralela.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-20-64748b?style=flat" alt="C++20">
  <img src="https://img.shields.io/badge/CMake-3.20%2B-64748b?style=flat" alt="CMake 3.20 o superior">
  <img src="https://img.shields.io/badge/OpenMP-64748b?style=flat" alt="OpenMP">
  <img src="https://img.shields.io/badge/MPI-64748b?style=flat" alt="MPI">
  <img src="https://img.shields.io/badge/CUDA-12.5%2B-64748b?style=flat" alt="CUDA 12.5 o superior">
</p>

<p align="center">
  Proyecto académico de Ingeniería de Software<br>
  Universidad Nacional Mayor de San Marcos · UNMSM
</p>

## Acerca del proyecto

Conway Parallel utiliza el Juego de la Vida de Conway para implementar, visualizar y
comparar distintos modelos de programación paralela. Es una aplicación de terminal que
permite ejecutar un mismo tablero en CPU, en varios procesos, en GPU o repartido entre
varias computadoras, y medir qué se gana en cada caso.

## Características

- **Simulación:** carga de patrones y evolución del tablero.
- **Catálogo interactivo:** explorar y previsualizar patrones antes de elegir uno.
- **Visualización didáctica:** cómo se reparte el trabajo entre hilos, procesos o bloques de GPU.
- **Comparación de motores:** tiempos, estadísticas, speedup y verificación de resultados.
- **Escalabilidad:** efecto de la cantidad de hilos, procesos o tamaño de bloque.
- **Clúster:** didáctica y benchmark distribuidos entre varios equipos.
- **Entradas reproducibles:** tableros definidos por dimensiones, densidad y semilla.

## Modelos de ejecución

| Modelo | Cómo paraleliza | Disponible en |
|---|---|---|
| Secuencial | Un solo hilo; referencia para comparar | Simulación, didáctica y benchmark |
| OpenMP | Hilos que comparten memoria | Simulación, didáctica y benchmark |
| MPI | Procesos que reparten filas e intercambian bordes | Simulación, didáctica y benchmark |
| MPI + OpenMP | Procesos con varios hilos cada uno | Didáctica y benchmark |
| CUDA | Bloques de hilos en una GPU NVIDIA | Simulación, didáctica y benchmark |
| Clúster MPI | Procesos en varias computadoras conectadas en red | Didáctica y benchmark |

Cada motor se verifica contra el resultado secuencial.

## Inicio rápido

### Requisitos

- Linux o WSL2.
- Compilador C++20 con OpenMP, CMake 3.20 o superior, MPI C++ y Git.
- Python 3 para las pruebas y el clúster.
- Para CUDA: GPU NVIDIA y CUDA 12.5 o superior.

La primera configuración descarga [FTXUI](https://github.com/ArthurSonzogni/FTXUI), por
lo que necesita acceso a la red.

### Compilar y ejecutar

```bash
cmake -S . -B build
cmake --build build -j"$(nproc)"
./build/conway
```

Para mediciones existe el perfil Release con G++ 14:

```bash
cmake --preset experimental-release
cmake --build --preset experimental-release
./build-release/conway
```

### Con CUDA

La compilación con CUDA incorpora el motor de GPU a los anteriores. El siguiente perfil
está preparado para Ubuntu 24.04 / WSL2, CUDA 12.5, G++ 12 y una RTX 3050:

```bash
cmake --preset experimental-cuda-release
cmake --build --preset experimental-cuda-release
./build-cuda-release/conway
```

Para otras GPU o rutas, consulta la [guía de CUDA](docs/CUDA.md).

### Clúster

Ejecutar entre varias computadoras requiere MPICH compilado con `ch4:ofi` en cada
equipo. La [guía del clúster](docs/CLUSTER.md) explica la instalación, la red y el uso.

## Uso básico

| Tecla en el menú | Acción |
|---|---|
| `C` | Catálogo de patrones (`U` confirma el patrón) |
| `M` | Seleccionar motor |
| `R` | Configurar recursos |
| `V` | Simulación |
| `D` | Visualización didáctica |
| `B` | Benchmark |
| `Q` | Salir |

El clúster se abre desde la opción **Clúster** del menú. La lista completa de controles
está en la [guía de la interfaz](docs/UI.md).

El benchmark de la PC admite tableros que quepan en 1024 MiB (por ejemplo
8000 × 8000). `CONWAY_BENCH_MEM_MIB` fija otro límite al abrir la app:
`CONWAY_BENCH_MEM_MIB=2048 ./build-mpich-release/conway`.

Al terminar un benchmark, `E` exporta sus resultados en CSV a una carpeta
`benchmark-local-<ancho>x<alto>-…` dentro de la carpeta actual.

## Pruebas

```bash
env -u COLORTERM ctest --test-dir build --output-on-failure
```

La suite completa tarda alrededor de 15 minutos. Detalles en la
[guía de pruebas](docs/TESTING.md).

## Estructura del repositorio

```text
conway-parallel/
├── include/        # Cabeceras y contratos
├── src/            # Aplicación, motores, MPI e interfaz
├── scripts/        # Clúster y herramientas auxiliares
├── tests/          # Pruebas automatizadas
├── patterns/       # Tableros de ejemplo
├── cmake/          # Módulos de compilación y definición de pruebas
├── docs/           # Documentación
└── CMakeLists.txt  # Configuración de compilación
```

## Documentación

| Documento | Contenido |
|---|---|
| [Informe](docs/INFORME.md) | Algoritmos, resultados y hallazgos |
| [Arquitectura](docs/ARCHITECTURE.md) | Componentes y contratos |
| [Interfaz](docs/UI.md) | Pantallas y controles |
| [CUDA](docs/CUDA.md) | Compilación, uso y diseño del motor GPU |
| [Clúster](docs/CLUSTER.md) | Ejecución entre varias computadoras |
| [Pruebas](docs/TESTING.md) | Suite automatizada y validación |
| [Algoritmos (PDF)](docs/Conway_Parallel_Documentacion_Algoritmos.pdf) | Explicación de los motores Secuencial y OpenMP |

## Equipo

| Integrante | Integrante |
|---|---|
| Ryan Bernal | Manuel Guzmán |
| Iris Hanampa | Jeanmarco Rosales |
| Álvaro Díaz | Ronald Munayco |
| Valeria Ccahuana | Claudia Bautista |

---

<p align="center">Conway Parallel · UNMSM · 2026</p>
