# Interfaz de terminal

## Arquitectura

La interfaz interactiva usa FTXUI v5.0.0, fijado en CMake al commit
`cdf28903a7781f97ba94d30b79c3a4b0c97ccce7`. CMake obtiene la dependencia con
`FetchContent`; no se requiere instalar una biblioteca FTXUI del sistema.

- `src/app/console/app.cpp` conserva la ruta existente para stdin no interactivo y
  selecciona la TUI cuando stdin y stdout están conectados a una TTY.
- `src/app/tui/ftxui_app.cpp` conecta navegación, catálogo, selección de motor,
  configuración OpenMP, simulación y benchmark con componentes FTXUI.
- `src/app/simulation/simulation.cpp` conserva el estado de avance, reproducción y
  reinicio; `src/app/experiments/benchmark.cpp` mantiene la metodología de medición.
- `src/app/simulation/pattern_catalog.cpp` descubre archivos `.txt` en `patterns/` y
  utiliza el cargador existente para validarlos.
- `src/ui/board_view.cpp` y `src/ui/simulation_layout.cpp` siguen disponibles
  para las demos y superficies de UI no interactivas; la TUI renderiza los
  estados reales de `conway::Game` mediante elementos FTXUI.

La interfaz no duplica reglas de Conway ni modifica los motores. CURRENT muestra
la generación confirmada. NEXT local se calcula sobre una copia al actualizar
la sesión, fuera del render; MPI muestra solo CURRENT confirmado.

## Pantalla de inicio

Desde 100 columnas, el menú ocupa la columna izquierda y a su lado hay una vista
previa animada de la opción resaltada. Debajo, si quedan filas, se muestran los
datos del equipo y los últimos benchmarks exportados en la carpeta actual.
`CONWAY_ANIMATION=0` deja la animación quieta. El título grande aparece desde
80×28; en las pantallas de trabajo (didáctica, ejecución, resultados), desde 36 filas.

## Refresco y ciclo de eventos

FTXUI gestiona el bucle de eventos, los menús, los campos de entrada y la
restauración de la pantalla alternativa. En FTXUI v5.0.0, `ScreenInteractive`
serializa la pantalla completa en cada redibujado. Para no enviar ese frame
completo en cada tecla, `DifferentialOutputBuffer` rasteriza el documento
FTXUI, compara sus filas con el frame anterior y escribe solo las filas que
cambiaron usando movimientos de cursor ANSI estándar. Al cambiar las
dimensiones, se hace un repintado completo para limpiar residuos.

La reproducción usa un temporizador que publica un evento FTXUI cada 150 ms;
no mantiene un bucle de render activo ni bloquea la entrada. En pausa no se
programan eventos de reproducción, por lo que el estado visual queda quieto
hasta que el usuario actúe o el terminal cambie de tamaño. El benchmark corre
en un worker y publica su resultado al hilo de UI mediante un evento; trabaja
con una copia de la entrada activa.

La pantalla alternativa y el modo de terminal se restauran al terminar el
bucle, incluidos errores manejables. La interfaz usa secuencias ANSI estándar
para cursor y color; no utiliza salida sincronizada experimental. `NO_COLOR=1`
desactiva el color, pero conserva los bloques monocromáticos de las células.

## Navegación y controles

El menú principal agrupa, sin títulos seleccionables:

- Modos principales: Visualización didáctica (D), Benchmark (B).
- Explorar patrones: Catálogo de patrones (C).
- Configuración: Seleccionar motor (M), Configurar recursos (R).
- Salir (Q/0), separado al final.

Flechas/Tab navegan; Enter activa. Recursos muestra hilos OpenMP o procesos MPI
según el motor; Secuencial informa un hilo de cálculo sin ajustes. Los valores
OpenMP/MPI se conservan al cambiar motor.

La evolución normal se explora en el catálogo mediante una sesión Secuencial
independiente del motor configurado. Enter abre la ficha; Espacio pausa/reproduce,
R reinicia y pausa, y U / Usar patrón confirma exclusivamente la entrada inicial
validada. M valida una ruta externa sin confirmar automáticamente. Flechas en la
ficha desplazan el tablero; D/Tab alterna lista y ficha. X abandona; Esc vuelve a
lista y después al destino. Explorar nunca modifica la entrada confirmada.

El catálogo conserva bordes y estados de células, muestra generación y estado y
adapta lista/ficha al tamaño disponible. El worker existente de SimulationSession
realiza la reproducción fuera de Render. Al salir se detiene y drena antes de
permitir mediciones.

## Didáctica y experimentos

El modo didáctico prepara una generación real en un worker: StepTrace local o
TRACE_STEP MPI.
Muestra CURRENT/NEXT y trabajo por hilo con reloj didáctico independiente
(inicialmente 2 segundos por etapa a 1×). Arranca automáticamente y continúa entre
generaciones. `N` avanza una etapa en pausa; espacio pausa/reanuda incluso durante
captura; `R` reinicia conservando pausa y velocidad; `+`/`-` ajustan velocidad.
Esc solicita cierre asíncrono y vuelve al menú. No es una cronología real entre hilos.

Benchmark abre Comparación de motores, Escalabilidad y Resultados de la sesión.
Comparación permite elegir Secuencial, OpenMP y MPI (mínimo dos). Solo Secuencial
está marcado inicialmente. Los hilos OpenMP y procesos MPI se configuran por
separado; sin Secuencial, speedup y eficiencia respecto de él son N/D.
Escalabilidad permite elegir OpenMP/MPI y editar una lista de hilos/procesos.
Ambos formularios permiten patrón cargado o tablero generado, generaciones,
calentamientos y repeticiones. Tab/Mayús+Tab cambia campo; Espacio marca motores;
Enter activa. La entrada generada no reemplaza el patrón de simulación.

La ejecución congela configuración, genera/copia entrada antes de medir y usa
un worker persistente. Esc regresa sin cancelar el trabajo ni modificarlo al
editar. Solo hay un experimento activo; se bloquean otros cálculos competidores.
Al salir con trabajo activo se anuncia cierre pendiente hasta terminar, sin
cancelación forzada. Los errores conservan el último resultado o la evidencia
parcial de la ejecución fallida. MPI usa procesos nuevos y calentamientos por
sesión en cada turno, con cierre confirmado antes del siguiente participante.

Comparación y Escalabilidad presentan Resumen/Muestras/Método: ←→ cambia vista,
↑↓ desplaza, Home/End extremos, Esc configuración o Benchmark según procedencia.
El gráfico de escalabilidad ordena las solicitudes; cada resultado identifica
su recurso y las muestras conservan el orden experimental. El gráfico muestra speedups válidos, referencia 1.00× y eje X
categórico explícito, con escala lineal o log1p(S). No dibuja línea ideal.

En 120×40 tabla/gráfico pueden convivir si caben; en 80×24 se prioriza acceso por
desplazamiento. Valores extensos usan registros etiquetados. El redondeo es solo
visual; N/D no significa cero. Equipos efectivos son observados y pueden diferir
de solicitudes. El catálogo conserva una limitación de espacio en 50×24.

El benchmark histórico `runBenchmark()` sigue disponible para compatibilidad y
consola; su orden y resumen de equipos difieren del ejecutor configurable.
CSV existe como API, sin acción
FTXUI. Resultados de sesión no es un historial persistente.

## Dependencia y compilación

Requisitos: C++20, CMake 3.20 o posterior, OpenMP, MPI C++ y Git para que
`FetchContent` obtenga el commit fijado de FTXUI en la primera configuración.

```bash
cmake -S . -B build
cmake --build build
./build/conway
```

Para ejecutar la suite automatizada:

```bash
ctest --test-dir build --output-on-failure
bash tests/run_input_tests.sh
bash tests/test_engine_selection.sh build/conway
bash tests/test_app_functional.sh build/conway
```

Las pruebas funcionales usan una PTY cuando está disponible para comprobar
renderizado monocromático y la grilla, navegación por submenús con flechas y
Enter, cambio de patrón, avance, pausa sin escrituras periódicas,
redimensionamiento y restauración del terminal.

## Adaptación al tamaño de terminal

La composición amplia se conserva desde 120 columnas y 40 filas. Por debajo,
el encabezado usa el título de una fila; el subtítulo se conserva cuando hay
al menos 64 columnas y más de 28 filas. La barra contextual sigue mostrando
el patrón, motor e hilos solicitados.

En simulación, `V` alterna CURRENT/NEXT cuando no caben juntos. Cada panel
necesita al menos 26 columnas y la cuadrícula reserva tres columnas por celda;
se mantienen dos paneles si caben horizontalmente y hay espacio para cinco
filas lógicas (o todo el patrón, si es más corto). Las flechas desplazan el
viewport del tablero. El indicador informa el intervalo visible.

En el catálogo, `D` alterna entre lista y detalle. En la lista, ↑/↓ seleccionan
patrones; en el detalle, las flechas desplazan el tablero CURRENT sin cambiar
el patrón. La vista previa usa Secuencial: `N` avanza, Espacio pausa/reproduce
y `R` reinicia. `U` confirma la entrada inicial validada, aunque la vista previa
haya avanzado. La selección y la generación se conservan al redimensionar.

Catálogo y didáctica local usan celdas contiguas. En color, los tableros grandes
pueden representar dos filas lógicas en una línea de terminal mediante medios
bloques. El indicador siempre cuenta células lógicas, no líneas físicas.
Sin color se usan células de una o dos columnas, sin comprimir filas con color.
La primera y la última fila/columna siguen siendo accesibles con las flechas.

En didáctica, las flechas desplazan el viewport compartido por CURRENT/NEXT
en todos los tamaños. `T` alterna los tableros y la lista completa de
trabajadores; ↑/↓ y `PgUp`/`PgDn` recorren esa lista sin limitarla a ocho
trabajadores. En compacto, `V` alterna los tableros. Cuando ambas generaciones
están visibles, `V` no cambia ninguna selección interna. Los controles de
reproducción mantienen su funcionamiento. Los formularios experimentales conservan el desplazamiento
al mover el foco con Tab/Mayús+Tab; los resultados conservan sus pestañas y
el desplazamiento con flechas, Inicio y Fin.

El redimensionamiento conserva simulaciones, borradores y resultados; no
relanza experimentos. Por debajo de 40×18 se muestra un aviso de tamaño
insuficiente. Este mínimo reserva espacio para la identidad, un panel con sus
controles y la ayuda inferior. Los tableros grandes usan un viewport: para
ver otras células hay que desplazarlo. La vista amplia conserva la tabla resumida
de trabajadores; `T` permite consultar la lista completa.

La geometría de Catálogo y Didáctica se calcula a partir del rectángulo que
FTXUI asigna finalmente al área de tableros, después del contenido circundante.
Se reserva espacio para células completas, sus bordes y un indicador compartido con
los intervalos de filas y columnas visibles. Si ni siquiera cabe una celda
con sus controles, esa región muestra un aviso de espacio insuficiente.
Al redimensionar se conservan región activa y offsets que sigan siendo válidos;
los demás offsets se ajustan al nuevo rango sin reiniciar el estado.

## MPI desde los modos actuales

M en el selector de motor elige MPI; Recursos configura P (1..1024, inicialmente 1).
No se crea ningún rank al seleccionar motor, recursos o explorar el catálogo.
El catálogo siempre reproduce Secuencial. MPI sigue disponible en Didáctico y
Benchmark configurable; sus motores, protocolo y metodología no cambian.

La entrada didáctica MPI ofrece Global/Local/Explicación, selección de rank y
halos/NEXT revelados según la etapa.
Una sesión didáctica MPI abierta o cerrándose impide medir. En benchmark, el
principal MPI es MAX entre ranks y los tiempos auxiliares se muestran separados.

## Simulación normal y CUDA

V abre el patrón confirmado en simulación normal. M → G selecciona CUDA cuando
está compilado y disponible; R en el menú configura recursos y B lo hace dentro
de la simulación. CUDA ofrece 8×8, 16×16 (predeterminado) y 32×8. N avanza en
pausa, Esp/P reproduce, R reinicia, Esc/X vuelve al menú y V retoma el mismo estado.
Los ajustes pausan; Enter/atajo confirma y Esc cancela sin cambiar generación.
Motor, GPU y geometría se muestran desde datos guardados, sin consultar CUDA al
renderizar. Los fallos conservan el snapshot confirmado y se recuperan con U.
El catálogo sigue previsualizando con Secuencial. CUDA dispone de didáctico manual con D sobre la misma sesión y participa en el
benchmark configurable. Véase [CUDA.md](CUDA.md#cuda-en-selección-y-simulación-normal-2026-10-29)
para comandos exactos y diagnóstico de disponibilidad en ON/OFF.

## Didáctico CUDA manual

Con CUDA seleccionado, D (desde menú o simulación normal) pausa la simulación y
abre exploración conceptual. HJKL mueve hilo; [/] bloque; N siguiente hilo; las
flechas desplazan el viewport. G avanza una generación CUDA real. B conserva el
selector de tres presets; R reinicia y U recupera errores. V alterna tablero y
detalle; PgUp/PgDn desplazan detalle y Home vuelve al inicio. Esc/X/Q vuelve al
menú conservando selección y estado. No hay reproducción automática ni velocidad.

El tablero usa la geometría, espaciado, colores y bordes del renderer didáctico
compartido. La selección lleva @1/@0 (viva/muerta) sobre ámbar; los vecinos :1/:0
sobre azul. Sin color se mantienen los marcadores, selección invertida y vecinos
subrayados. El bloque seleccionado tiene contorno cian (invertido sin color),
sin rellenar cada célula. La leyenda muestra las mismas muestras visuales.

Línea gruesa: límite real de bloque; fina en el perímetro: corte por el borde real
del tablero; discontinua: recorte por viewport, incluso si coincide con un límite
de bloque. Los vecinos pueden cruzar los bloques. Un hilo exterior conserva su
diagnóstico sin mover la cámara hacia una célula ficticia. El tablero 5×5 ocupa
solo 5×5, sin rellenarlo hasta 16×16 con símbolos exteriores.

A alterna cobertura secundaria compacta: extensión lanzada, posiciones exteriores
y mapa acotado de bloques en detalle; en terminal pequeña, A:+cantidad en la
leyenda y V para detalle. No cambia posición, tamaño ni píxeles del tablero real.
Se conserva al volver al menú y entrar de nuevo. El aviso conceptual queda visible;
la predicción es CPU con B3/S23 compartida y se distingue del avance G real.
A 40×18 se prioriza tablero y detalle esencial, sin consultar CUDA, copiar el
estado completo ni reconstruir mapas al renderizar.

### Explicación MPI por etapas

Las seis etapas muestran el reparto, los dos intercambios de bordes, el cálculo
de una celda, la actualización del tablero y el resultado. El resumen del proceso
seleccionado usa títulos discretos y bloques separados; conserva las capturas
reales y muestra únicamente los tableros correspondientes a la etapa actual.
D abre la ayuda técnica y vuelve a la vista anterior sin avanzar la generación.
V conserva la navegación entre vista global, local y ayuda. Flechas y Home/End
desplazan el contenido; [ y ] cambian el proceso seleccionado.

### CUDA en Benchmark

Comparación de motores ofrece CUDA con un bloque 8x8, 16x16 o 32x8. Escalabilidad
ofrece CUDA como estudio de bloques en una GPU, con una lista sin duplicados.
Resultados de la sesión conserva resumen, muestras y método. El tiempo principal
es evolución residente; preparación, descarga y operación completa aparecen
separados en las muestras. La eficiencia CUDA no aplica (se representa con un guion). Sin disponibilidad CUDA se
muestra el diagnóstico y no se sustituye por CPU.

### Cobertura de las vistas de benchmark

| Estudio | Motores/configuraciones | Resumen | Muestras | Método |
|---|---|---|---|---|
| Comparación de motores | Secuencial, OpenMP, MPI y CUDA | Tabla compacta | Tablas por motor y ronda | Explicación breve |
| Escalabilidad OpenMP | Hilos solicitados y observados | Tabla y gráfica proporcional | Tablas por configuración y ronda | Procedimiento y gráfica |
| Escalabilidad MPI | Procesos solicitados y observados | Tabla y gráfica proporcional | Tablas por configuración y ronda | Procedimiento, comunicación y gráfica |
| Bloques CUDA | Bloques 8x8, 16x16 y 32x8 en una GPU | Tabla y gráfica categórica | Estadísticas por bloque y mediciones | Tiempo residente y comparación de bloques |

D muestra u oculta los detalles técnicos en Muestras y Método de todos estos
estudios. Las gráficas comparten el mismo formato y no dibujan valores N/D como
cero. En CUDA, cambiar bloques no equivale a aumentar recursos físicos; la
aceleración usa la referencia secuencial y la eficiencia no aplica. Los estados
incompletos, resultados distintos y fallos de limpieza permanecen visibles.

### Presentación y reproducción didáctica MPI/CUDA

MPI muestra generación, estado de reproducción, velocidad y paso actual, con el
paso en cian, reproducción en verde suave y pausa en ámbar. Las filas usan texto
RGB claro sobre fondo oscuro y una marca del color del proceso. Sus celdas tienen
dos caracteres interiores, igual que CUDA; el ancho sobrante no estira el tablero.
La captura técnica y la leyenda completa se consultan con D.

CUDA tiene un panel propio separado del contexto del patrón. Espacio/P reproduce
o pausa generaciones reales y +/- cambia entre 0.25x, 0.5x, 1x, 2x, 4x y 8x.
G pausa y avanza una generación; N y HJKL exploran hilos sin calcular generaciones.
Cada tick confirma como máximo una generación y refresca la evaluación de la
celda seleccionada. Salir, abrir ajustes de bloque, reiniciar o recuperar detiene
la reproducción. V conserva la explicación conceptual y los controles completos.

La didáctica CUDA muestra el reparto por bloques con tintes suaves y una tabla
compacta de hilos/celdas válidas. El hilo seleccionado presenta una matriz 3x3,
la suma de sus vecinos y la regla B3/S23 concreta, identificada como predicción
CPU para la próxima generación. La tabla sigue el bloque seleccionado y no
ensancha las celdas ni cambia el tablero al activar la cobertura A.

### Detalles y desplazamiento de resultados

Resumen, Muestras y Método permanecen accesibles con ←/→. En Muestras y Método,
`D` muestra u oculta detalles técnicos. Los identificadores originales de muestra
se consultan en los detalles, sin cambiar el orden ni el contenido de las mediciones.
El identificador de ejecución se conserva al final del contenido desplazable;
Inicio/Fin y las flechas permiten recorrerlo. Los párrafos reservan todas sus
líneas al cambiar el ancho de terminal, sin perder su final ni relanzar el estudio.

En CUDA a 40×18 el pie muestra los controles esenciales en una sola línea.
`V` abre los controles completos y la explicación; PgUp/PgDn recorre el detalle.
Una posición exterior se identifica como «POSICIÓN EXTERIOR» y no marca una célula
válida como sustituta.
