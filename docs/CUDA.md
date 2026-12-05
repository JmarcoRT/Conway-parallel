# Backend CUDA

El motor CUDA ejecuta el Juego de la Vida en una GPU NVIDIA. Está disponible en la
simulación normal, en la visualización didáctica y en el benchmark. Se habilita al
compilar con `CONWAY_ENABLE_CUDA=ON`; sin esa opción el resto del proyecto funciona
igual, sin buscar el toolkit ni enlazar `cudart`.

## Requisitos y compilación

- GPU NVIDIA y `nvcc` 12.5 o superior.
- Linux o WSL2 con G++ 12, además de los requisitos generales del proyecto.

Para Ubuntu 24.04 / WSL2 con CUDA 12.5 y arquitectura 86 (RTX 3050):

```bash
cmake --preset experimental-cuda-release
cmake --build --preset experimental-cuda-release
./build-cuda-release/conway
```

En otro entorno, configura las rutas y la arquitectura (`86` para RTX 3050, `75` para
GTX 1650). El compilador anfitrión debe fijarse en la primera configuración del build.

```bash
cmake -S . -B build-cuda \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=/usr/bin/g++-12 \
  -DCONWAY_ENABLE_CUDA=ON \
  -DCMAKE_CUDA_COMPILER=/usr/local/cuda-12.5/bin/nvcc \
  -DCMAKE_CUDA_HOST_COMPILER=/usr/bin/g++-12 \
  -DCONWAY_CUDA_ARCHITECTURES=86
cmake --build build-cuda -j2
```

Tener el toolkit no implica tener una GPU disponible: la aplicación distingue build sin
CUDA, GPU ausente u oculta y errores de driver o runtime, y muestra el diagnóstico. En
ningún caso sustituye CUDA por CPU de forma silenciosa.

## Uso en la aplicación

Carga un patrón desde el catálogo (`C`, elegir y confirmar con `U`) y selecciona CUDA en
**Seleccionar motor** (`M`, luego `G`). En **Configurar recursos** (`R`) se elige el
tamaño de bloque: `1` = 8×8, `2` = 16×16 (predeterminado), `3` = 32×8.

### Simulación (`V`)

| Control | Acción |
|---|---|
| Espacio / `P` | Reproducir o pausar |
| `N` | Avanzar un paso en pausa |
| `R` | Reiniciar |
| Flechas | Mover el área visible |
| `D` | Abrir la vista didáctica CUDA |
| `M` / `B` | Cambiar motor / configurar recursos |
| `U` | Recuperar la sesión tras un error |
| `Esc` / `X` | Volver al menú |

### Visualización didáctica (`D`)

Explica cómo se reparte el tablero en bloques e hilos. Es una vista conceptual: no
representa el orden real de ejecución en la GPU ni mide ocupación.

| Control | Acción |
|---|---|
| `[` / `]` | Bloque anterior o siguiente |
| `H` `J` `K` `L` | Moverse entre hilos del bloque |
| `N` | Siguiente hilo |
| Espacio / `P` | Reproducir o pausar generaciones CUDA reales |
| `+` / `-` | Velocidad, de 0.25x a 8x |
| `G` | Avanzar una generación |
| `B` / `M` | Cambiar bloque / motor |
| `A` | Resumen de cobertura |
| `V`, PgUp/PgDn, Home | Ver y desplazar la explicación |
| `R` / `U` | Reiniciar / recuperar tras un error |
| `Esc` / `X` / `Q` | Volver al menú |

El panel muestra `blockIdx`, `threadIdx` y las fórmulas
`columna = blockIdx.x * blockDim.x + threadIdx.x` y
`fila = blockIdx.y * blockDim.y + threadIdx.y`. Los índices empiezan en cero. La
predicción del siguiente estado se calcula en CPU con la misma función B3/S23 que usa el
kernel. Los hilos que caen fuera del tablero no leen ninguna célula.

## Diseño

### Reparto 2D

Cada hilo representa una posición del tablero: `x` recorre columnas e `y` recorre filas.
La cuadrícula es `ceil(ancho / bloque.x) × ceil(alto / bloque.y)`. Los hilos exteriores
aportan cero a la reducción de población y participan en las barreras del bloque. Por
ejemplo, un tablero 37×53 con bloques 16×16 usa una cuadrícula 3×4: 3072 posiciones
lanzadas, 1111 de ellas exteriores. Una cuadrícula que exceda los límites del dispositivo
se rechaza; nunca se omiten células.

La regla B3/S23 se comparte entre CPU y GPU en `include/core/detail/bs23_rule.hpp`.

### Memoria y propiedad

`core::CudaBackend` posee mediante RAII dos buffers con halo en la GPU, un contador de
población y un stream propio. Los buffers permanecen en la GPU entre pasos: `step()` no
reserva memoria ni copia tableros al host. `snapshot()` devuelve una copia independiente
del estado en CPU. El backend se puede mover, no copiar.

Los fallos producen `CudaError` con código y operación. Una instancia con un fallo de
ejecución o transferencia queda invalidada y debe reconstruirse.

### Integración con `Game`

```cpp
conway::Game game(input);
game.setCudaBlockSize(conway::core::kCudaBlock32x8);
game.setEngine(conway::Engine::CUDA);
game.step();  // Excepción si CUDA no está compilado o disponible.
```

`Game` conserva el estado confirmado en CPU y crea el backend al primer paso. Cada paso
publica el resultado solo si se completa; ante un error se mantiene el último estado
confirmado y el siguiente intento reconstruye la GPU desde él. Editar células, limpiar el
tablero, cambiar de motor o avanzar en CPU descarta la caché. Copiar un `Game` copia solo
el estado CPU.

`planCudaLaunch(ancho, alto, bloque)` calcula la geometría sin toolkit ni GPU, aunque no
certifica los límites de un dispositivo concreto.

## Benchmark

CUDA participa en **Comparación de motores** y, en **Escalabilidad**, compara tamaños de
bloque en una misma GPU.

- La medición usa `CudaBackend::runBatch`: los tableros permanecen en la GPU durante todo
  el lote y hay una sola sincronización final.
- El tiempo principal cubre la evolución desde el registro del primer evento hasta que
  termina el trabajo del stream. La preparación, la descarga del estado final y la
  operación completa se muestran aparte y no se suman al principal.
- Cada calentamiento y muestra parte de la generación cero con un backend nuevo. El
  resultado se compara célula por célula con la referencia secuencial, fuera del reloj.
- Speedup = mediana secuencial / mediana CUDA. La eficiencia no aplica: los hilos de un
  bloque no equivalen a procesos MPI ni a hilos OpenMP.
- Ante un error se conserva el estudio parcial. Si no puede confirmarse la liberación de
  recursos, el resultado lo declara y la interfaz bloquea nuevas mediciones.

La exportación CSV está disponible por API e incluye bloque, cuadrícula, tiempos
auxiliares y datos de la GPU y del toolkit.

## Pruebas

```bash
env -u COLORTERM ctest --test-dir build-cuda -R '^(cuda_|game_cuda_)' --output-on-failure
```

Cubren la equivalencia exacta con el motor secuencial (dimensiones irregulares, patrones
y los tres tamaños de bloque), la validación de entradas, la ausencia de dispositivo y la
limpieza de recursos ante fallos de la API simulados. Las pruebas que necesitan GPU se
marcan como omitidas si no hay un dispositivo visible.

## Limitaciones

- No existe un motor combinado MPI + CUDA.
- La validación en GPU se hizo en una RTX 3050. La ejecución de la aplicación en una
  GTX 1650 y la revisión de memoria con Compute Sanitizer siguen pendientes.
- Cada paso de la simulación descarga el estado completo a la CPU, por lo que en tableros
  grandes los controles pueden responder con retraso.
- En tableros pequeños la GPU puede resultar más lenta que la CPU.
