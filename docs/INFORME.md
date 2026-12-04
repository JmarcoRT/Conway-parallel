# Paralelización del Juego de la Vida de Conway: de un hilo a un clúster híbrido

Borrador de informe con estructura de artículo, base para la versión en LaTeX.

## Resumen

Se implementa el autómata celular de Conway (regla B3/S23) con seis estrategias de
ejecución: secuencial, OpenMP, MPI, MPI+OpenMP, CUDA y un clúster híbrido distribuido
entre dos computadoras. Todas parten del mismo tablero y su resultado se verifica contra
una referencia. En una sola PC, para un tablero de 8000 × 8000 y 1000 generaciones, la
versión secuencial tarda 249.8 s, OpenMP con 20 hilos 26.8 s (9.3×) y CUDA 4.8 s (51.7×).
El clúster, que además cambia la representación de datos a 1 bit por celda, calcula ese
tablero en 0.62 s y alcanza tableros de 30000 × 30000 en 2.1 s. El análisis separa cuánto
de la ganancia proviene del algoritmo, cuánto del paralelismo y cuánto se pierde en
comunicación.

**Palabras clave:** autómata celular, cómputo paralelo, stencil, OpenMP, MPI, CUDA,
descomposición de dominio, bloqueo temporal, balanceo de carga.

## 1. Introducción

El Juego de la Vida es un caso representativo de los cálculos tipo *stencil*: cada
elemento de una malla se actualiza a partir de sus vecinos. La regla es simple y el
trabajo por celda es pequeño, por lo que el rendimiento queda limitado por el acceso a
memoria, la sincronización y la comunicación más que por la aritmética.

### 1.1 Objetivos

1. Implementar el mismo problema sobre memoria compartida, memoria distribuida, GPU y un
   clúster de equipos distintos.
2. Medir tiempo, aceleración y eficiencia con resultados verificados.
3. Identificar qué limita a cada estrategia al crecer el tablero.

### 1.2 Preguntas de investigación

- **P1.** ¿Qué aceleración consigue cada modelo de programación en un mismo equipo?
- **P2.** ¿A partir de qué tamaño compensa distribuir el cálculo entre dos equipos?
- **P3.** ¿Cuánto aporta cambiar la representación de los datos frente a añadir
  procesadores?
- **P4.** ¿Cómo repartir el trabajo entre equipos de distinta capacidad?

## 2. Fundamentos

### 2.1 Regla B3/S23

Sobre una malla de `H × W` celdas, cada una viva (1) o muerta (0), con `n` vecinas vivas
entre las 8 que la rodean:

- una celda muerta **nace** si `n = 3`;
- una celda viva **sobrevive** si `n = 2` o `n = 3`;
- en cualquier otro caso queda muerta.

Todas las celdas se actualizan a la vez: la generación `t+1` depende solo de la `t`. El
borde es muerto: fuera del tablero no hay vecinos vivos (no es toroidal).

### 2.2 Representación

El tablero se guarda en un arreglo contiguo por filas con un marco de una celda muerta
(*halo*), de modo que `stride = W + 2` y no hacen falta comprobaciones de borde. Se usan
dos arreglos, `current` y `next` (doble búfer), que se intercambian al terminar cada
generación.

### 2.3 Métricas

| Métrica | Definición |
|---|---|
| Aceleración | `S = T_secuencial / T_paralelo` |
| Eficiencia | `E = S / p`, con `p` hilos o procesos |
| Rendimiento | `R = W · H · G / T` (celdas actualizadas por segundo) |

La ley de Amdahl acota la aceleración para un problema de tamaño fijo según su fracción
secuencial; la de Gustafson describe cómo mejora al crecer el problema junto con los
recursos.

## 3. Algoritmos

En todos los casos, salvo indicación:

- **Entrada común:** tablero inicial `H × W` (patrón o generado con semilla y densidad) y
  número de generaciones `G`.
- **Salida común:** tablero tras `G` generaciones, población viva y tiempo del cálculo.
- **Costo:** `O(W · H · G)` operaciones y `O(W · H)` memoria.

### 3.1 Secuencial

Es la referencia: define el resultado correcto y el tiempo base.

- **Entrada:** `current`, `H`, `W`, `G`.
- **Salida:** `current` en la generación `G` y población.

```text
para t = 1 .. G:
    vivas ← 0
    para r = 1 .. H:
        para c = 1 .. W:
            n ← suma de las 8 vecinas de current[r][c]
            next[r][c] ← (n = 3) o (current[r][c] = 1 y n = 2)
            vivas ← vivas + next[r][c]
    intercambiar(current, next)
```

Representación: 1 byte por celda. Un hilo.

### 3.2 OpenMP (memoria compartida)

- **Entrada:** la del secuencial más el número de hilos `p`.
- **Salida:** la del secuencial más el número de hilos realmente usados.

```text
para t = 1 .. G:
    en paralelo con p hilos, reducción(+ : vivas):
        para r = 1 .. H, reparto estático:      // bloques contiguos de filas
            para c = 1 .. W:
                next[r][c] ← regla(current, r, c)
                vivas ← vivas + next[r][c]
    // barrera implícita
    intercambiar(current, next)
```

- **Descomposición:** por filas contiguas, unas `H/p` por hilo.
- **Sin condiciones de carrera:** todos leen `current`; cada hilo escribe filas propias
  de `next`.
- **Sincronización:** una reducción y una barrera por generación.

### 3.3 MPI (memoria distribuida)

- **Entrada:** tablero en el proceso 0, número de procesos `P`.
- **Salida:** tablero reunido en el proceso 0, población y tiempo del proceso más lento.

```text
proceso 0 reparte filas contiguas entre los P procesos          (Scatterv)
cada proceso reserva sus filas más una fila halo arriba y abajo
para t = 1 .. G, en cada proceso:
    enviar mi primera fila arriba y recibir la fila halo de abajo   (Sendrecv)
    enviar mi última fila abajo y recibir la fila halo de arriba    (Sendrecv)
    calcular mis filas con el recorrido secuencial
    población global ← suma de las poblaciones locales              (Allreduce)
    intercambiar(current, next)
proceso 0 reúne el tablero final                                 (Gatherv)
```

- **Descomposición:** de dominio, unidimensional por filas.
- **Comunicación por generación:** dos filas de `W` bytes por frontera y una reducción
  colectiva.

### 3.4 MPI + OpenMP (híbrido en un equipo)

Igual que MPI, pero cada proceso calcula sus filas con el recorrido de OpenMP usando `t`
hilos. Solo el hilo principal llama a MPI. La configuración medida es `P × t = 2 × 10`.

### 3.5 CUDA (GPU)

- **Entrada:** tablero, `G` y tamaño de bloque (por ejemplo 16 × 16).
- **Salida:** tablero final, población y tiempo del lote.

```text
copiar el tablero a la memoria de la GPU (una vez)
para t = 1 .. G:
    población ← 0
    lanzar una malla de ceil(W/bx) × ceil(H/by) bloques:
        cada hilo (una celda):
            si (fila, columna) cae en el tablero: next ← regla(current)
        el bloque suma sus celdas vivas en memoria compartida (reducción en árbol)
        un hilo del bloque agrega el parcial con atomicAdd
    intercambiar punteros current ↔ next en la GPU
sincronizar y copiar el resultado a la CPU
```

- **Paralelismo:** de datos, un hilo por celda, agrupados en bloques.
- **El tablero permanece en la GPU** entre generaciones: no hay copias por paso.

### 3.6 Clúster híbrido distribuido

Combina MPI entre equipos, OpenMP dentro de cada uno y una representación de 1 bit por
celda.

- **Entrada:** nodos conectados, tablero (o semilla, densidad y tamaño), `G`.
- **Salida:** población y suma de comprobación del tablero final, tiempos por etapa y por
  nodo.

#### 3.6.1 Núcleo de 64 celdas por operación

Cada palabra de 64 bits guarda 64 celdas. Las 8 vecinas se obtienen desplazando las
palabras de las filas superior, propia e inferior, y se suman con **sumadores completos
construidos con operaciones lógicas**, en paralelo para los 64 bits:

```text
(a1, a2) ← suma de las 3 vecinas superiores      // unidades y doses
(c1, c2) ← suma de las 3 vecinas inferiores
(b1, b2) ← suma de las 2 vecinas laterales
unos     ← a1 xor b1 xor c1
acarreo  ← mayoría(a1, b1, c1)
exactamente_un_dos ← exactamente una de {a2, b2, c2, acarreo} vale 1
siguiente ← exactamente_un_dos y (unos o actual)
```

En procesadores con AVX2 el compilador procesa varias palabras por instrucción.

#### 3.6.2 Bloqueo temporal

En vez de recorrer todo el tablero una generación a la vez, cada hilo copia una **banda
de filas** a un búfer privado de 256 KiB y la avanza **16 generaciones** antes de volver
a memoria principal. La banda incluye 16 filas de margen por lado; en cada generación
deja de ser exacta una fila del borde, y al final solo se escriben las filas propias.
Las bandas se asignan dinámicamente, lo que compensa núcleos de distinta velocidad.

#### 3.6.3 Halos profundos

Entre equipos se intercambian **16 filas fantasma** cada 16 generaciones, con mensajes no
bloqueantes (`Isend`/`Irecv`) simultáneos hacia ambos vecinos. Se paga una latencia de red
cada 16 generaciones en lugar de una por generación.

#### 3.6.4 Reparto según la capacidad de cada nodo

```text
al formar el grupo, cada nodo mide cuántas celdas por milisegundo calcula
filas_i ← H · capacidad_i / Σ capacidades          (mínimo 1; sobrantes por mayor resto)
tras los calentamientos, si el cálculo más largo dura al menos 200 ms:
    capacidad_i ← punto medio entre la capacidad actual y la medida
    repartir de nuevo
```

El umbral y el promedio evitan que una medición ruidosa desbalancee el grupo.

#### 3.6.5 Tableros gigantes

Para tableros de más de 64 Mi celdas, **cada nodo genera solo sus filas** (generador
`splitmix64` con una secuencia por fila), de modo que el tablero completo nunca existe en
un solo equipo. La verificación compara población inicial, población final y una suma de
comprobación por filas.

Como la versión secuencial tardaría de minutos a horas, su tiempo se **estima**: se miden
200 generaciones iniciales y 50 posteriores sobre un tablero de referencia de
2048 × 2048, las generaciones restantes se cargan al costo de las posteriores y el total
se escala por número de celdas. Además se estima el tiempo de **un solo hilo con el
núcleo de 64 celdas**, que permite separar el efecto del algoritmo.

## 4. Metodología experimental

### 4.1 Equipos

| | PC (nodo 0) | Laptop (nodo 1) |
|---|---|---|
| Procesador | Intel Core i7-12700F (12 núcleos, 20 hilos, L3 25 MiB) | 16 hilos — *[completar modelo]* |
| GPU | NVIDIA GeForce RTX 3050, 6 GiB | no utilizada |
| Memoria disponible | 7.7 GiB asignados a WSL2 | *[completar]* |
| Sistema | Ubuntu 24.04 sobre WSL2 | *[completar]* |
| Red | *[completar: tipo de enlace entre ambos equipos]* | |

Software: C++20. Mediciones locales: Open MPI 4.1.6, CUDA 12.5 (`g++` 12.4). Clúster:
MPICH 4.2.3, compilación `Release` con `-O3`.

### 4.2 Parámetros

| Parámetro | Valor |
|---|---|
| Tableros | 4000², 8000², 16000², 30000² |
| Densidad inicial | 30 % |
| Semilla | 42 |
| Generaciones | 1000 |
| Calentamientos | 1 |
| Repeticiones medidas | 3 (se reporta la mediana) |
| Configuraciones locales | Secuencial; OpenMP 20; MPI 8; MPI+OpenMP 2×10; CUDA 16×16 |
| Clúster | 2 nodos, 36 hilos en total |

### 4.3 Qué se mide

| Motor | Alcance del cronómetro |
|---|---|
| Secuencial, OpenMP | las `G` generaciones |
| MPI, híbrido | el proceso más lento: cálculo, halos y reducciones; sin arranque, reparto ni recolección |
| CUDA | el lote en la GPU; sin la carga inicial ni la descarga final |
| Clúster | cálculo, halos y reducción final; reparto y recolección se reportan aparte |

Cada resultado se compara con la referencia: celda por celda en los equipos locales y en
tableros de hasta 8000², y por población y suma de comprobación en los gigantes.

## 5. Resultados

Los valores marcados con **†** son **estimaciones**, no mediciones.

### 5.1 Tiempo de ejecución (segundos)

| Motor | 4000² | 8000² | 16000² | 30000² |
|---|---:|---:|---:|---:|
| Secuencial | 62.09 | 249.78 | 999 † | 3513 † |
| OpenMP (20 hilos) | 7.61 | 26.80 | 107 † | 377 † |
| MPI (8 procesos) | 13.04 | 49.79 | 199 † | 700 † |
| MPI+OpenMP (2×10) | 7.73 | 30.61 | 122 † | 430 † |
| CUDA (16×16) | 1.48 | 4.83 | 19.3 † | 68 † |
| Clúster, cálculo | 0.50 | 0.62 | 1.01 | 2.11 |
| Clúster, con reparto y recolección | 3.41 | 11.05 | 1.19 | 2.64 |

**Cómo se estimaron los † locales:** el tiempo medido en 8000² multiplicado por la razón
de celdas (4 para 16000² y 14.0625 para 30000²). Supone que el costo por celda se
mantiene; entre 4000² y 8000² (4 veces más celdas) el tiempo creció 4.02× en secuencial,
3.52× en OpenMP, 3.82× en MPI, 3.96× en el híbrido y 3.26× en CUDA. No contempla que esos
tableros podrían no caber en la memoria disponible.

### 5.2 Aceleración respecto al secuencial

| Motor | 4000² | 8000² | 16000² | 30000² |
|---|---:|---:|---:|---:|
| OpenMP (20) | 8.2 | 9.3 | 9.3 † | 9.3 † |
| MPI (8) | 4.8 | 5.0 | 5.0 † | 5.0 † |
| MPI+OpenMP (2×10) | 8.0 | 8.2 | 8.2 † | 8.2 † |
| CUDA | 41.9 | 51.7 | 51.7 † | 51.7 † |
| Clúster, cálculo | 125 | 401 | 993 † | 1663 † |
| Clúster, total | 18 | 23 | 839 † | 1330 † |

En 16000² y 30000² las estimaciones locales repiten por construcción la aceleración de
8000². La aplicación del clúster, con su propia estimación secuencial (1048 s y 3642 s,
sección 3.6.5), informa 1042× y 1724×; ambas estimaciones difieren menos de 5 %.

### 5.3 Eficiencia en un equipo

| Motor | Trabajadores | 4000² | 8000² |
|---|---:|---:|---:|
| OpenMP | 20 | 40.8 % | 46.6 % |
| MPI | 8 | 59.5 % | 62.7 % |
| MPI+OpenMP | 20 | 40.2 % | 40.8 % |

### 5.4 Rendimiento (miles de millones de celdas por segundo)

| Motor | 4000² | 8000² |
|---|---:|---:|
| Secuencial | 0.26 | 0.26 |
| OpenMP | 2.1 | 2.4 |
| MPI | 1.2 | 1.3 |
| MPI+OpenMP | 2.1 | 2.1 |
| CUDA | 10.8 | 13.2 |
| Clúster, cálculo | 32 | 103 |

En 16000² y 30000² el clúster alcanza 254 y 426 miles de millones de celdas por segundo.

### 5.5 Clúster por etapas (ms, medianas)

| Tablero | Reparto | Cálculo | Recolección | Filas PC / laptop | Cómputo PC / laptop | Halos PC / laptop |
|---|---:|---:|---:|---|---|---|
| 4000² | 1329 | 496 | 1411 | 2264 / 1736 | 59 / 63 | 430 / 442 |
| 8000² | 5252 | 623 | 5177 | 4528 / 3472 | 115 / 128 | 492 / 494 |
| 16000² | 159 | 1006 | 23 | 9073 / 6927 | 466 / 466 | 521 / 532 |
| 30000² | 481 | 2112 | 69 | 17809 / 12191 | 1322 / 1500 | 744 / 583 |

El tiempo de halos incluye la espera al vecino. En 4000² una de las tres repeticiones
tardó 892 ms frente a 477–496 ms de las otras, por lo que se usa la mediana. En 16000² y
30000² el reparto y la recolección son breves porque cada nodo genera sus filas y solo se
reúne la verificación.

### 5.6 Algoritmo frente a paralelismo

| Tablero | Secuencial (1 byte) | 1 hilo, 64 celdas | Clúster, 36 hilos | Ganancia del algoritmo | Ganancia del paralelismo | Eficiencia |
|---|---:|---:|---:|---:|---:|---:|
| 4000² | 63.2 s | 0.28 s | 0.50 s | 225× | 0.57× | 1.6 % |
| 8000² | 252.0 s | 1.04 s | 0.62 s | 243× | 1.7× | 4.6 % |
| 16000² | 1048 s † | 4.11 s † | 1.01 s | 255× † | 4.1× † | 11.3 % † |
| 30000² | 3642 s † | 19.3 s † | 2.11 s | 188× † | 9.2× † | 25.4 % † |

Los secuenciales de esta tabla son los de las sesiones del clúster.

## 6. Análisis y hallazgos

### H1. El mayor salto viene de la representación de los datos

Pasar de 1 byte a 1 bit por celda y sumar 64 vecindades a la vez rinde, **en un solo
hilo**, entre unas 190 y 250 veces más que la referencia secuencial. Es más de lo que aporta
cualquier modelo paralelo con la representación original. Responde a P3: antes de añadir
procesadores conviene revisar cuánto trabajo y cuánta memoria cuesta cada elemento.

Debe leerse con cuidado: la referencia secuencial usa un recorrido sencillo, celda por
celda, y una comparación justa del paralelismo del clúster usa como base el hilo de 64
celdas (tabla 5.6).

### H2. El núcleo rápido traslada el límite a la memoria

Un núcleo que consume datos tan rápido queda esperando a la memoria principal en cuanto
el tablero no cabe en caché. El bloqueo temporal, que reutiliza cada banda en caché
durante 16 generaciones, fue necesario para que los tableros grandes escalaran con los
hilos: en mediciones de desarrollo (fuera de las tablas de la sección 5), la PC sola pasó
de unos 50 a entre 300 y 400 miles de millones de celdas por segundo.

### H3. Distribuir solo compensa cuando el problema es grande

En 4000², los dos equipos tardan **más** que un solo hilo con el mismo núcleo (0.57×): el
cómputo dura unos 60 ms y los halos más de 400 ms. La ventaja crece a 1.7×, 4.1× y 9.2×
conforme el cómputo por nodo aumenta más rápido que la frontera a comunicar: el trabajo
crece con el área (`W · H`) y los halos con el ancho (`W`). Responde a P2 y es una
ilustración directa del argumento de Gustafson.

### H4. El reparto y la recolección pueden dominar el tiempo total

En 8000², calcular toma 0.62 s y mover el tablero 10.4 s: la aceleración baja de 401× a
23×. Generar cada franja en su nodo elimina casi todo ese costo en los tableros gigantes
(menos de 0.6 s en 30000²). Es la práctica habitual en cómputo de alto rendimiento: los
datos nacen y permanecen donde se procesan.

### H5. Repartir según capacidad equilibra equipos distintos

La PC recibe entre 57 % y 59 % de las filas y los tiempos de cómputo quedan parejos
hasta 16000² (466 ms en ambos). En 30000² queda una diferencia de 13 % (1322 frente a
1500 ms), margen de mejora para el reajuste. Responde a P4.

### H6. OpenMP escala por debajo de su número de hilos

Con 20 hilos se obtiene entre 8× y 9×. El procesador tiene 12 núcleos físicos de dos
clases (8 de rendimiento y 4 de eficiencia); los hilos adicionales comparten núcleo y
todos compiten por el mismo ancho de banda de memoria. El reparto estático obliga además
a esperar en cada barrera al núcleo más lento.

### H7. En un solo equipo, MPI no aporta sobre memoria compartida

MPI con 8 procesos logra mejor eficiencia por trabajador (60–63 %), pero menor
aceleración absoluta porque usa menos. El híbrido 2 × 10 queda a la par o por debajo de
OpenMP (30.61 frente a 26.80 s en 8000²): añade intercambio de halos y reducciones sin
añadir núcleos. Su razón de ser aparece al cruzar la frontera de un equipo.

### H8. La GPU gana ventaja con el tamaño

CUDA pasa de 41.9× en 4000² a 51.7× en 8000². La explicación probable es que el costo
fijo de lanzar el kernel en cada generación pesa menos cuando hay más celdas. Usa la representación de
1 byte por celda, así que admite todavía la mejora de H1.

## 7. Amenazas a la validez

- El clúster y los motores locales **no usan el mismo algoritmo**; las aceleraciones del
  clúster mezclan algoritmo y paralelismo.
- Los valores † son extrapolaciones y no sustituyen mediciones.
- Tres repeticiones permiten una mediana, no un intervalo de confianza.
- Las pruebas locales y las del clúster usan distintas bibliotecas MPI.
- WSL2 añade una capa de virtualización y la red entre equipos introduce variabilidad.
- Los alcances de medición difieren entre motores (sección 4.3).
- Un solo tipo de entrada: tablero aleatorio de densidad 30 %.

## 8. Conclusiones y trabajo futuro

1. En un equipo, la GPU es la opción más rápida (51.7× en 8000²), seguida de OpenMP.
2. La representación compacta de los datos aporta más que añadir procesadores.
3. El clúster compensa en tableros grandes; en los pequeños la red cuesta más que el
   cálculo que ahorra.
4. Distribuir la generación de datos y repartir según la capacidad son necesarios para
   que el clúster sea útil.

Trabajo futuro: llevar el núcleo de 64 celdas a OpenMP y CUDA para comparar los modelos
con igual representación; superponer cómputo y comunicación; estudiar la profundidad de
halo según la latencia de la red; probar una red cableada y más nodos; y aumentar las
repeticiones para reportar intervalos de confianza.

## Referencias

Verificar los datos bibliográficos antes de citarlos en la versión final.

1. M. Gardner. *Mathematical Games: The fantastic combinations of John Conway's new
   solitaire game "life"*. Scientific American, 223(4), 1970.
2. G. M. Amdahl. *Validity of the single processor approach to achieving large scale
   computing capabilities*. AFIPS Spring Joint Computer Conference, 1967.
3. J. L. Gustafson. *Reevaluating Amdahl's law*. Communications of the ACM, 31(5), 1988.
4. S. Williams, A. Waterman, D. Patterson. *Roofline: an insightful visual performance
   model for multicore architectures*. Communications of the ACM, 52(4), 2009.
5. Message Passing Interface Forum. *MPI: A Message-Passing Interface Standard*.
6. OpenMP Architecture Review Board. *OpenMP Application Programming Interface*.
7. NVIDIA Corporation. *CUDA C++ Programming Guide*.

## Anexo: correspondencia con el código

| Parte | Archivo |
|---|---|
| Regla B3/S23 | `include/core/detail/bs23_rule.hpp` |
| Secuencial | `src/core/engines/sequential.cpp` |
| OpenMP | `src/core/engines/openmp.cpp` |
| MPI y híbrido | `src/core/engines/mpi.cpp`, `src/mpi/worker.cpp` |
| CUDA | `src/core/engines/cuda.cu` |
| Núcleo de 64 celdas y bloqueo temporal | `src/core/engines/bits.cpp` |
| Lote distribuido y halos profundos | `src/core/engines/mpi_batch.cpp` |
| Reparto de filas | `src/mpi/partition.cpp`, `src/cluster/capacity.cpp` |
| Tableros gigantes | `src/cluster/giant.cpp`, `src/input/row_generator.cpp` |
| Estimación del secuencial | `src/app/cluster/giant_benchmark.cpp` |
