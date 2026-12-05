<div align="center">

# 🧬 Conway Parallel

### El Juego de la Vida, de un solo hilo a un clúster híbrido

<p>
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus&logoColor=white" alt="C++20">
  <img src="https://img.shields.io/badge/CMake-3.20%2B-064F8C?style=flat-square&logo=cmake&logoColor=white" alt="CMake 3.20 o superior">
  <img src="https://img.shields.io/badge/OpenMP-hilos-53BFD0?style=flat-square" alt="OpenMP">
  <img src="https://img.shields.io/badge/MPI-procesos%20y%20cl%C3%BAster-5F9EE8?style=flat-square" alt="MPI">
  <img src="https://img.shields.io/badge/CUDA-GPU-76B900?style=flat-square&logo=nvidia&logoColor=white" alt="CUDA">
  <br>
  <img src="https://img.shields.io/github/last-commit/JmarcoRT/Conway-parallel?style=flat-square&color=53BFD0&label=%C3%BAltimo%20commit" alt="Último commit">
  <img src="https://img.shields.io/github/repo-size/JmarcoRT/Conway-parallel?style=flat-square&color=5F9EE8&label=tama%C3%B1o" alt="Tamaño del repositorio">
  <img src="https://img.shields.io/github/contributors/JmarcoRT/Conway-parallel?style=flat-square&color=62E889&label=equipo" alt="Contribuyentes">
</p>

<p>
  <a href="#-demo"><img src="https://img.shields.io/badge/Demo-1b242d?style=for-the-badge" alt="Demo"></a>
  <a href="#-resultados"><img src="https://img.shields.io/badge/Resultados-1b242d?style=for-the-badge" alt="Resultados"></a>
  <a href="#-inicio-rápido"><img src="https://img.shields.io/badge/Inicio_r%C3%A1pido-1b242d?style=for-the-badge" alt="Inicio rápido"></a>
  <a href="#-documentación"><img src="https://img.shields.io/badge/Documentaci%C3%B3n-1b242d?style=for-the-badge" alt="Documentación"></a>
  <a href="#-equipo"><img src="https://img.shields.io/badge/Equipo-1b242d?style=for-the-badge" alt="Equipo"></a>
</p>

</div>

## 🎬 Demo

<div align="center">
  <img src="docs/media/demo.svg" width="100%" alt="Recorrido por Conway Parallel: menú, catálogo de patrones, visualización didáctica y benchmark">
  <br>
  <sub>Grabación de la aplicación real: menú, catálogo, vista didáctica y benchmark en una i7-12700F con RTX 3050.</sub>
</div>

## 💡 Acerca del proyecto

Conway Parallel utiliza el Juego de la Vida de Conway para implementar, visualizar y
comparar distintos modelos de programación paralela. Es una aplicación de terminal que
permite ejecutar un mismo tablero en CPU, en varios procesos, en GPU o repartido entre
varias computadoras, y medir qué se gana en cada caso.

## ✨ Características

- **Simulación:** carga de patrones y evolución del tablero.
- **Catálogo interactivo:** explorar y previsualizar patrones antes de elegir uno.
- **Visualización didáctica:** cómo se reparte el trabajo entre hilos, procesos o bloques de GPU.
- **Comparación de motores:** tiempos, estadísticas, speedup y verificación de resultados.
- **Escalabilidad:** efecto de la cantidad de hilos, procesos o tamaño de bloque.
- **Clúster:** didáctica y benchmark distribuidos entre varios equipos.
- **Entradas reproducibles:** tableros definidos por dimensiones, densidad y semilla.

## ⚙️ Modelos de ejecución

| Modelo | Cómo paraleliza | Disponible en |
|---|---|---|
| Secuencial | Un solo hilo; referencia para comparar | Simulación, didáctica y benchmark |
| OpenMP | Hilos que comparten memoria | Simulación, didáctica y benchmark |
| MPI | Procesos que reparten filas e intercambian bordes | Simulación, didáctica y benchmark |
| MPI + OpenMP | Procesos con varios hilos cada uno | Didáctica y benchmark |
| CUDA | Bloques de hilos en una GPU NVIDIA | Simulación, didáctica y benchmark |
| Clúster MPI | Procesos en varias computadoras conectadas en red | Didáctica y benchmark |

Cada motor se verifica contra el resultado secuencial.

## 📊 Resultados

Tablero de 8000 × 8000 durante 1000 generaciones (densidad 30 %, mediana de 3 repeticiones):

| Ejecución | Tiempo | Aceleración |
|---|---:|---:|
| Secuencial | 249.8 s | 1× |
| OpenMP, 20 hilos | 26.8 s | 9.3× |
| MPI, 8 procesos | 49.8 s | 5.0× |
| MPI + OpenMP, 2 × 10 | 30.6 s | 8.2× |
| CUDA, RTX 3050 | 4.8 s | 52× |
| **Clúster de 2 equipos** ¹ | **0.62 s** | **403×** |

<sub>¹ Tiempo de simulación; con reparto y recolección del tablero son 11.05 s. El clúster usa además un núcleo que calcula 64 celdas por operación, que por sí solo, en un hilo, ya es unas 243× más rápido que el secuencial del clúster: la ventaja no se debe solo a sumar equipos. PC: i7-12700F; laptop: Ryzen 7 5825U, por Wi-Fi.</sub>

## 🚀 Inicio rápido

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

## ⌨️ Uso básico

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

## 🧪 Pruebas

```bash
env -u COLORTERM ctest --test-dir build --output-on-failure
```

La suite completa tarda alrededor de 15 minutos. Detalles en la
[guía de pruebas](docs/TESTING.md).

## 📂 Estructura del repositorio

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

## 📚 Documentación

| Documento | Contenido |
|---|---|
| [Arquitectura](docs/ARCHITECTURE.md) | Componentes y contratos |
| [Interfaz](docs/UI.md) | Pantallas y controles |
| [CUDA](docs/CUDA.md) | Compilación, uso y diseño del motor GPU |
| [Clúster](docs/CLUSTER.md) | Ejecución entre varias computadoras |
| [Pruebas](docs/TESTING.md) | Suite automatizada y validación |
| [Algoritmos (PDF)](docs/Algorithm-documentation.pdf) | Explicación de los motores Secuencial y OpenMP |

## 👥 Equipo

<div align="center">

<table>
<tr>
<td align="center" width="25%"><a href="https://github.com/SimplyChloe"><img src="https://github.com/SimplyChloe.png" width="96" alt="Ryan Bernal"><br><b>Ryan Bernal</b><br><sub>@SimplyChloe</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/davguzm20"><img src="https://github.com/davguzm20.png" width="96" alt="Manuel Guzmán"><br><b>Manuel Guzmán</b><br><sub>@davguzm20</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/irishbe"><img src="https://github.com/irishbe.png" width="96" alt="Iris Hanampa"><br><b>Iris Hanampa</b><br><sub>@irishbe</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/JmarcoRT"><img src="https://github.com/JmarcoRT.png" width="96" alt="Jeanmarco Rosales"><br><b>Jeanmarco Rosales</b><br><sub>@JmarcoRT</sub></a></td>
</tr>
<tr>
<td align="center" width="25%"><a href="https://github.com/alvarodiazdionisio-cmd"><img src="https://github.com/alvarodiazdionisio-cmd.png" width="96" alt="Álvaro Díaz"><br><b>Álvaro Díaz</b><br><sub>@alvarodiazdionisio-cmd</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/msronald"><img src="https://github.com/msronald.png" width="96" alt="Ronald Munayco"><br><b>Ronald Munayco</b><br><sub>@msronald</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/JudithVCQ"><img src="https://github.com/JudithVCQ.png" width="96" alt="Valeria Ccahuana"><br><b>Valeria Ccahuana</b><br><sub>@JudithVCQ</sub></a></td>
<td align="center" width="25%"><a href="https://github.com/zzewkiki"><img src="https://github.com/zzewkiki.png" width="96" alt="Claudia Bautista"><br><b>Claudia Bautista</b><br><sub>@zzewkiki</sub></a></td>
</tr>
</table>

</div>

---

<div align="center">
<sub>Proyecto académico de Ingeniería de Software · Universidad Nacional Mayor de San Marcos · 2026</sub>
</div>
