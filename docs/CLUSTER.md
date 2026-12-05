# Cluster de Conway Parallel

## 1. Dependencias

```bash
sudo apt update
sudo apt install -y \
  build-essential cmake git python3 curl \
  libfabric-dev libfabric1 \
  libpsm-infinipath1 libpsm2-2 \
  librdmacm1 libibverbs1 \
  libnl-3-200 libnl-route-3-200 libnuma1
```

## 2. MPICH 4.2.3 con ch4:ofi

No usar el paquete `mpich` de Ubuntu.

```bash
cd /tmp
curl -L -o mpich.tar.gz \
  https://www.mpich.org/static/downloads/4.2.3/mpich-4.2.3.tar.gz
tar xzf mpich.tar.gz
cd mpich-4.2.3

./configure \
  --prefix=/opt/mpich \
  --disable-fortran \
  --disable-shared \
  --enable-fast=O2 \
  --with-device=ch4:ofi

make -j"$(nproc)"
sudo make install
```

## 3. ZeroTier

Network ID del grupo: **`b9a18a606f5c2d47`**.

```bash
curl -s https://install.zerotier.com | sudo bash
sudo zerotier-cli join b9a18a606f5c2d47
```

En el panel de ZeroTier: **Member Devices -> Authorize All**.

`cluster.py` no necesita `sudo` para ZeroTier: primero consulta
`zerotier-cli -j listnetworks` y, si la red ya está en estado `OK`, no vuelve a
unirse. Para que `zerotier-cli` funcione con tu usuario normal, copia una vez
el token (en la máquina donde corre el servicio zerotier-one):

```bash
sudo cp /var/lib/zerotier-one/authtoken.secret ~/.zeroTierOneAuthToken
sudo chown "$USER" ~/.zeroTierOneAuthToken && chmod 600 ~/.zeroTierOneAuthToken
zerotier-cli listnetworks      # debe responder sin sudo
```

Si algo falla, el error muestra el comando, el código de salida y el mensaje
real de `zerotier-cli`.

### 3.1 Windows + WSL2: mirrored o NAT

| Equipo | Modo de red de WSL2 | Funciona |
|---|---|---|
| Windows 11 22H2 o posterior | `mirrored` (recomendado) | Sí, con menos latencia y más opciones de conexión DIRECT |
| Windows 10 (o Windows 11 sin mirrored) | `nat` (por defecto) | Sí, igual; ZeroTier suele ir por RELAY y con más latencia |

El modo `mirrored` **solo existe en Windows 11 22H2+**. Para activarlo, crea
`%UserProfile%\.wslconfig` en Windows:

```ini
[wsl2]
networkingMode=mirrored
```

Luego en PowerShell `wsl --shutdown`, vuelve a abrir Ubuntu y reinicia ZeroTier
(`sudo service zerotier-one restart`). En Windows 10 no hagas nada: el lobby y
MPI funcionan igual por NAT; solo cuesta algo más de latencia (los halos
profundos del benchmark la amortiguan).

**Windows 10 con WSL en NAT dentro de la misma casa:** dos equipos con la misma
IP pública, uno de ellos detrás del NAT de WSL, pueden acabar con una ruta de
ZeroTier de peor calidad que entre casas distintas (RELAY o una ruta directa con
MTU efectivo menor; ver 4.2). En el aula o en la misma Wi-Fi, con todos los
equipos en la misma red local, se espera una ruta DIRECT y mejor.

**Servidor en Windows 11 con mirrored:** el firewall de Hyper-V bloquea por
defecto las conexiones entrantes hacia WSL (el lobby HTTP y los puertos MPI).
En PowerShell **como administrador**, una vez:

```powershell
Set-NetFirewallHyperVVMSetting -Name '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -DefaultInboundAction Allow
```

### 3.2 Fedora (y contenedores distrobox)

Abre el firewall para la interfaz de ZeroTier (el nombre empieza por `zt`):

```bash
ip -o link | grep zt                      # p. ej. ztabcdef12
sudo firewall-cmd --permanent --zone=trusted --add-interface=ztabcdef12
sudo firewall-cmd --reload
```

Si el proyecto corre **dentro de un contenedor distrobox** y ZeroTier está
instalado en el host Fedora:

1. En el **host**, copia el token (comandos de la sección 3) para que
   `zerotier-cli` funcione sin sudo.
2. Dentro del contenedor, usa el `zerotier-cli` del host:

   ```bash
   export CONWAY_ZEROTIER_CLI='distrobox-host-exec zerotier-cli'
   distrobox-host-exec zerotier-cli listnetworks   # comprobación
   ```

   Añádelo a `~/.bashrc` del contenedor para no repetirlo. Si `zerotier-cli`
   no está en el PATH del contenedor, `cluster.py` ya prueba
   `distrobox-host-exec` por su cuenta.
3. distrobox comparte la red del host, así que la interfaz `zt…` y su IP se ven
   también dentro del contenedor; MPICH se compila e instala dentro del
   contenedor como en la sección 2.

## 4. Clonar y compilar

```bash
git clone -b develop \
  https://github.com/JmarcoRT/conway-parallel.git conway-parallel
cd conway-parallel

cmake -S . -B build-mpich-release \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF \
  -DMPI_CXX_COMPILER=/opt/mpich/bin/mpicxx \
  -DMPI_C_COMPILER=/opt/mpich/bin/mpicc
```

- **Clientes:** basta el binario MPI:
  `cmake --build build-mpich-release --target conway_cluster -j"$(nproc)"`
- **Servidor (la app con interfaz):** compila todo:
  `cmake --build build-mpich-release -j"$(nproc)"`

Si ya tenías el proyecto clonado: `git fetch origin && git checkout
develop && git pull` y vuelve a compilar. Todos los
nodos deben tener la misma versión.

Compilar siempre en `Release` (sin optimizar, cada nodo es varias veces más
lento). CMake usa `Release` si no se indica tipo, y el servidor escribe en su
log `[build] AVISO` si algún nodo no es `Release`. `cluster.py` usa
`build-mpich-release/conway_cluster` (o `build-mpich/` si es el único que
existe); `--binary` o `CONWAY_CLUSTER_BIN` lo cambian.

## 4.1 Comprobar la red antes de la sesión

En cada nodo, con las IPs ZeroTier de los demás:

```bash
python3 scripts/cluster/cluster.py netcheck 10.3.109.13 10.3.109.196 10.3.109.247
```

Todos los pares deben salir `DIRECT` y con RTT bajo (pocos ms en la misma red).
Si sale `RELAY`, ver la sección 3.1.

`netcheck` también muestra el MTU de la interfaz `zt*` y, hacia cada IP,
prueba paquetes con «no fragmentar» de 1200, 1280, 1400, 1500 bytes y del MTU de
la interfaz (`ping -M do -s …`). Si los grandes se pierden, avisa y da el
comando exacto (sección 4.2). `doctor` hace lo mismo hacia el servidor en un
cliente configurado con `init`. `--skip-mtu` omite la prueba.

## 4.2 MTU de ZeroTier: cuándo bajarlo

ZeroTier usa MTU 2800 en su interfaz. Si en el camino real entre dos equipos
caben menos bytes (p. ej. un NAT de WSL dentro de la misma casa), los paquetes
grandes se pierden sin aviso: `ping` normal funciona, el lobby funciona, pero
las conexiones TCP de MPI se quedan colgadas al mover datos grandes. Lo vimos
así: `ping -M do -s 1200 <IP>` pasaba y `ping -M do -s 1372 <IP>` no, y el
benchmark se quedaba en `simulation begin`.

Arreglo, en **los dos equipos** del par afectado (Linux/WSL; el nombre de la
interfaz lo da `ip -o link | grep zt` o el propio `netcheck`):

```bash
sudo ip link set dev zt3hhnmtji mtu 1200
```

Usa el valor que sugiere `netcheck` (el mayor tamaño que pasa). **Se pierde al
reiniciar ZeroTier o WSL** (`wsl --shutdown`, reinicio de Windows, `service
zerotier-one restart`): vuelve a ejecutarlo tras reiniciar y antes de abrir el
lobby.

### Si se queda colgado en «simulation begin»

El cliente avisa solo si una etapa del benchmark (reparto, simulación,
recolección) pasa más de 60 s sin progreso (`CONWAY_CLUSTER_STALL_WARN` cambia
los segundos; en tableros grandes la simulación tiene un margen mayor). Para
confirmar que es la red, en el cliente y en el servidor:

```bash
ss -tni dst <IP ZeroTier del otro equipo>
```

Si las conexiones muestran `retrans:` creciendo o `backoff:` alto, se están
perdiendo paquetes: ejecuta `netcheck` hacia esa IP y baja el MTU como arriba.

### Guardar la salida del cliente

```bash
python3 scripts/cluster/cluster.py client --server-ip <IP> --http-port 8080 2>&1 | tee ~/cliente.log
```

## 5. Formar el cluster: lobby e «Iniciar cluster»

Ya no se fija el número de nodos de antemano ni hay plazo de espera: el
servidor abre un **lobby**, los clientes entran cuando pueden y el grupo se
forma con los presentes cuando el servidor pulsa **Iniciar cluster**.

**Servidor (app):**

```bash
./build-mpich-release/conway
```

Menú **Clúster** → IP del servidor (su IP ZeroTier) y puerto (8080) →
**Abrir lobby**. La pantalla muestra en vivo cada nodo (equipo, IP ZeroTier,
estado) y el total. **I** o **Enter** sobre «Iniciar cluster» arranca el grupo;
el botón queda atenuado mientras no haya al menos 1 cliente (2 nodos con el
servidor). Esc cierra el lobby.

**Cada cliente**, desde la raíz del repositorio (la app muestra el comando):

```bash
python3 scripts/cluster/cluster.py client --server-ip <IP ZeroTier del servidor> --http-port 8080
```

- Si el servidor aún no está arriba, el cliente reintenta cada 2 s sin límite.
- Ya en el lobby muestra: «Conectado al lobby…; esperando a que el servidor
  inicie el cluster». El número de nodo lo asigna el servidor al iniciar
  («Nodo asignado: 2 de 4»); `--node-id` ya no hace falta.
- Si un cliente se cierra antes de iniciar, desaparece de la lista en ~12 s sin
  afectar al resto.
- Al terminar una sesión, el cliente vuelve solo al lobby. Ctrl+C para salir;
  `--once` para salir tras una sesión.

**Si algo falla después de Iniciar** (un cliente se cae o no llega a conectar),
la app muestra el error (p. ej. «se perdió el cliente 2 (Fedora)»), detiene el
grupo y **reabre el lobby sin cerrarse**; los clientes que siguen vivos vuelven
solos y se puede pulsar Iniciar otra vez con los presentes.

Firewall del servidor: Linux con ufw `sudo ufw allow in on zt+`; Windows 11 con
mirrored, el comando de Hyper-V de la sección 3.1; Fedora, la zona `trusted`
de la sección 3.2.

Durante el benchmark, cada cliente imprime sus etapas (`Benchmark #3: reparto
de G0`, `simulación de …`, `recolección …`, `completado (cómputo … ms, halo …
ms)`); si una se queda parada, ver «Si se queda colgado» en la sección 4.2.

## 6. Modo terminal (sin la app)

```bash
python3 scripts/cluster/cluster.py init      # rol, Network ID, IP del servidor, patrón y pasos
python3 scripts/cluster/cluster.py server    # lobby en la terminal: Enter inicia, q + Enter sale
python3 scripts/cluster/cluster.py client    # en cada cliente, con su propio init (rol cliente)
```

`init` ya no pregunta «Nodos» ni «Nodo»; las configuraciones antiguas que los
tengan siguen funcionando (se ignoran). Cada sesión ejecuta la simulación de
comprobación (`PASS conway-cluster ...`) y vuelve al lobby.

## 7. Resultados

El servidor escribe:

```text
~/.config/conway/runtime/metrics.csv
~/.config/conway/runtime/board_final.txt
```

```text
PASS conway-cluster pattern=... P=4 steps=20 global_alive=4
```

## 8. Benchmark distribuido: ajustes y diagnóstico

Cada nodo calcula el benchmark con OpenMP usando todos sus hilos lógicos y
[64 celdas por operación](#cálculo-de-64-celdas-por-operación).
`CONWAY_CLUSTER_THREADS` fija otra cantidad y se exporta **en cada equipo**
antes de abrir la app o ejecutar el comando del cliente.

Al formar el grupo, cada nodo se calibra durante menos de un segundo y recibe
una franja de filas proporcional a su capacidad. Tras los calentamientos, si
el cómputo duró al menos 200 ms, el benchmark acerca las franjas a lo que
indican los tiempos reales. La pantalla «Sesión del
clúster» muestra los hilos y el porcentaje de filas de cada nodo, y la
eficiencia del benchmark se calcula sobre la suma de hilos.

Variables de entorno del **servidor** (rank 0 las decide para todo el grupo):

| Variable | Defecto | Efecto |
|---|---|---|
| `CONWAY_CLUSTER_BALANCE` | `1` | Reparto de filas proporcional a la capacidad medida de cada nodo. `0` = filas iguales. |
| `CONWAY_CLUSTER_HALO_DEPTH` | `16` | Halos profundos: intercambia k filas cada k generaciones (una sola latencia de red por cada k generaciones, ~3 % de cómputo extra). `0` = algoritmo original (dos `Sendrecv` por generación). |
| `CONWAY_CLUSTER_BENCH_MEM_MIB` | `1024` | Límite de memoria por equipo (MiB, entre 64 y 65536) que la app comprueba antes del benchmark. Se exporta al abrir la app: `CONWAY_CLUSTER_BENCH_MEM_MIB=2048 ./build-mpich-release/conway`. |
| `CONWAY_CLUSTER_BENCH_DIAG` | sin definir | `1` añade al registro de la sesión los tiempos de cada etapa de cada rank (`stage=transfer_g0`, `simulation begin/end`…). El resumen por nodo se guarda siempre. |
| `CONWAY_CLUSTER_DIAG_DIR` | `~/.config/conway/runtime/bench-diag` | Carpeta de los registros de sesión. |
| `CONWAY_CLUSTER_BENCH_WINDOW` | `8` | Bloques de 4 KiB por ventana en el reparto/recolección. |
| `CONWAY_CLUSTER_BENCH_TIMEOUT` | `1800` | Plazo (s) de cada orden de Benchmark. |

El reparto inicial y la recolección final viajan empaquetados a 1 bit por
celda (8 veces menos datos).

### Tableros gigantes

En el formulario del benchmark del clúster, un **tablero generado** de más de
67 108 832 celdas (por ejemplo 10000 × 10000) usa el modo gigante, hasta
2 147 483 647 celdas (unas 46000 × 46000):

- Cada nodo genera sus propias filas a partir de la semilla y la densidad; el
  tablero completo no existe en ningún equipo.
- Solo se ejecuta el clúster. El **secuencial es estimado**: se mide en la PC
  un tablero de 2048 × 2048 durante las primeras 200 generaciones y 50 más;
  las restantes se cobran al costo de estas últimas y todo se escala por celdas.
  La referencia de 64 celdas se mide con filas del ancho real en un tablero que
  no cabe en la caché. La aceleración y la eficiencia derivadas son estimadas.
- La comprobación compara población inicial, población final y suma de control
  entre todos los intentos.
- Cada nodo guarda sus filas con un bit por celda (unos 0,5 bytes por celda
  propia, copia con filas fantasma incluida).

### Cálculo de 64 celdas por operación

El benchmark del clúster calcula con un bit por celda: 64 celdas por palabra
(256 por instrucción con AVX2) y mensajes de halo ocho veces más pequeños. Cada
hilo avanza bandas de filas hasta 16 generaciones en un búfer que cabe en la
caché, así los tableros grandes no quedan limitados por la memoria. El
secuencial de la comparación sigue usando un byte por celda, así que la
**aceleración** incluye la mejora del método además del paralelismo. Para
separarlas, la app mide también un solo hilo con el método de 64 celdas; la
pantalla muestra cuánto aporta el paralelismo y la **eficiencia** se calcula
sobre ese valor (`sequential.packed_ms` en `metadata.csv`).

### Memoria

Antes de medir, la app estima la carga útil de cada equipo: en el servidor,
el tablero de entrada, el oráculo y el secuencial (dos búferes con borde cada
uno), G0 y el tablero reunido del rank 0 y su franja; en cada cliente, su franja
con halos. Ejemplos: 5000² con P=3 ≈ 191 MiB, 6000² con P=3 ≈ 275 MiB, 8000²
con P=4 ≈ 473 MiB (en loopback se midieron 312 MiB de la app + 189 MiB del
rank 0, y 78 MiB por cliente: unos 30 MiB por proceso son bibliotecas y MPICH).
El peor caso posible (64 M celdas con P=2) son ≈ 519 MiB, así que el límite por
defecto de 1024 MiB admite cualquier tablero hasta el tope MPI de 64 M celdas,
que se mantiene. Si se supera, el error muestra la estimación, el límite actual
y el valor de `CONWAY_CLUSTER_BENCH_MEM_MIB` que bastaría.

### Diagnóstico por nodo

Cada vez que se pulsa «Iniciar cluster», el servidor crea un archivo:

```text
~/.config/conway/runtime/bench-diag/sesion-AAAAMMDD-HHMMSS-P<N>.log
```

Contiene una cabecera con los ranks y sus equipos y, por cada intento de
benchmark, una línea por rank y otra con las etapas:

```text
[bench id=4 rank=1 host=PC resumen] rows=1333 compute_ms=6100.5 halo_ms=900.0 transfer_ms=1401.0 ...
[bench id=4 etapas] P=3 N=4000x4000 G=200 reparto_ms=812.2 simulacion_ms=9814.5 recoleccion_ms=640.0
```

Con `CONWAY_CLUSTER_BENCH_DIAG=1` incluye además el detalle de cada etapa. En
la app, en los resultados del benchmark, pestaña **Muestras**, la tecla **D**
muestra la tabla por nodo (equipo, cómputo, halo, transferencia; medianas),
cuál frena al grupo y la ruta del registro. **E** exporta, junto a
`samples.csv`, `summary.csv` y `metadata.csv`, un `ranks.csv` (una fila por
muestra MPI y rank, con P, las etapas de la muestra y los tiempos del rank) y
una copia `diagnostico-sesion.log`.

Cómo leerlo: un nodo lento muestra `compute_ms` alto y sus vecinos lo ven como
`halo_ms`; si todos tienen `halo_ms` alto con cómputo bajo, el límite es la
red. `transfer_ms` es el reparto más la recolección de ese rank.

### Pantalla de ejecución

Mientras el benchmark corre, la app muestra:

- **Cabecera:** N×N, generaciones, P, el intento en curso, el tiempo transcurrido, el total estimado
  y lo que falta.
- **Rondas:** `Referencia ✓  Calentamiento ✓  Ronda 1 ✓  Ronda 2 ▶  Ronda 3 ·`, con la línea de orden
  (`Orden: MPI distribuido → Secuencial`). El orden alterna en cada ronda medida.
- **Motor en curso:**
  - MPI muestra sus fases (`✓ reparto  ▶ simulación  · recolección`) con una barra por generación.
  - El secuencial muestra una sola barra.
- **Nodos:** equipo, fase, barra de cómputo y barra de espera de red de cada rank, y qué nodo es el
  más lento. Se compara el cómputo por generación.
- **Resultados parciales** tras cada ronda: `Secuencial 13.99 s · MPI 8.72 s · 1.60x (ronda 1)`.
- **Avisos en la misma pantalla, sin cerrar la app:**
  - en amarillo, un nodo sin avance durante más de `CONWAY_CLUSTER_STALL_WARN` s (60 por defecto),
    con `ss -tni dst <IP>` y `cluster.py netcheck <IP>`;
  - en rojo, un cliente caído, con los mismos comandos.

La estimación arranca con la fórmula calibrada: secuencial = 4,35 ns × celdas × generaciones, y
MPI = secuencial / P + 5,2 s de sobrecoste. Tras cada intento usa la media de los tiempos reales;
tras la primera ronda completa usa además el sobrecoste medido en ese grupo.

Esc pide confirmación: `¿Cancelar el benchmark? [S]í / [N]o`. Otro Esc o N sigue midiendo. Con S
espera a que termine el intento en curso y lo indica: `faltan ~X s`. Un segundo Esc cierra el grupo
de inmediato. Al terminar suena la campana del terminal.

| Tamaño del terminal | Disposición |
|---|---|
| menos de 80×24 | aviso «Agranda la terminal»; el benchmark sigue |
| desde 80×24 | compacto: una columna y «Nodo más lento: <equipo>», sin tabla |
| desde 100×30 | normal: progreso y, debajo, la tabla de nodos |
| desde 140×40 | amplio: la tabla de nodos junto al progreso |

Cada estado lleva un icono y un texto: ✓ hecho, ▶ en curso, · pendiente, ! aviso, ✗ error. El color
(cian, verde, amarillo, rojo, gris) solo refuerza. Variables de la **app**:

| Variable | Efecto |
|---|---|
| `CONWAY_ASCII=1` | Iconos de texto: `[ok] [!] [x] > .`, barras `#-` y `->`. Es automático si el locale no es UTF-8; `CONWAY_ASCII=0` fuerza UTF-8. |
| `NO_COLOR=1` | Sin colores; iconos y textos se mantienen. |
| `CONWAY_BELL=0` | Sin campana al terminar. |
| `CONWAY_PROGRESS=0` | Sin avance por generación, en el secuencial y en el MPI. Se exporta en el servidor y en cada cliente antes de `cluster.py client`. Las barras de simulación desaparecen y las mediciones son las de antes. |

**Coste del avance.** El contador es una variable atómica escrita con `memory_order_relaxed`:
- en el secuencial, una vez por generación;
- en MPI, solo en las fronteras de intercambio de halos (cada 16 generaciones con la profundidad
  por defecto), nunca dentro del cálculo de celdas.

Un hilo lo lee cada 0,5 s. En loopback (2000×2000, 200 generaciones, 3 repeticiones, P=3, 3 a
5 tandas alternadas) la diferencia entre activado y `CONWAY_PROGRESS=0` fue:
- secuencial: +0,11 %;
- MPI: +0,03 % (con `HALO_DEPTH=16`) y −0,33 % (con `HALO_DEPTH=0`).

Las dos están dentro del ruido.

**Qué viaja por la red.**
- Cada cliente añade a su latido HTTP (cada 2 s, unos 100 bytes) su fase y su avance:
  `GET /health/<sesión>/<nodo>?id=..&stage=..&done=..&total=..&compute=..&halo=..`.
- Solo lo envía si el servidor lo anuncia en la asignación (`"progress": 1`). Así, un cliente nuevo
  no confunde a un servidor antiguo.
- El servidor acepta latidos sin esos campos (clientes de la versión anterior); esos nodos aparecen
  como «sin datos».
- El rank 0 informa por su salida estándar local (`STAGE`, `PROGRESS`) y `cluster.py` envía a la
  app una línea `NODES` por segundo. Nada de esto pasa por MPI ni va al registro de sesión.
- Los porcentajes de los clientes llegan con hasta 2 s de retraso.

### Barrido para hallar el cruce con 4 nodos

Con `CONWAY_CLUSTER_BENCH_DIAG=1`, 200 generaciones y 3 muestras, comparar
secuencial frente a `mpi-distributed:4` para N = 1000, 1500, 2000, 3000, 4000,
6000 y 8000 (límite: 64 M celdas). Repetir con `CONWAY_CLUSTER_HALO_DEPTH=0` y
con el valor por defecto. El cruce es el menor N con speedup > 1.

## 9. Resultados de referencia

Mediciones reales del grupo, **entre casas por ZeroTier**: laptop servidor
(Windows 11, mirrored) + PC (Windows 10, NAT) + compañeras en WSL. G=200,
1 calentamiento, 3 repeticiones, mediana, mismo tablero de entrada. Puede haber
tráfico de otros programas en los equipos y en las redes domésticas.

| P | N | Secuencial (ms) | Cluster (ms) | Speedup |
|---|---|---|---|---|
| 3 | 1500 | 1955 | 2022 | 0.97× |
| 3 | 2000 | 3495 | 4193 | 0.83× |
| 3 | 3000 | 7852 | 6252 | 1.26× |
| 3 | 4000 | 14003 | 9814 | 1.43× |
| 4 | 4000 | 13984 | 8720 | 1.60× (desviación 239 ms) |
| 3 | 5000 | 21721 | 12856 | 1.69× (corrida única, sin calentamiento) |

Una tanda anterior de P=4, N=4000 con pestañas abiertas en los equipos dio
1.41× con desviación de 1891 ms: cerrar programas importa.

Modelo que encaja con los datos:

- Secuencial: T_seq ≈ 4.35 ns por celda y generación.
- Cluster: T_cluster ≈ T_seq / P + sobrecosto fijo, de unos 5.2 s a N=4000
  (red, reparto, recolección y espera en halos).
- Con P=3, el cruce (speedup = 1) está entre N=2000 y N=3000.

En una prueba presencial, con todos los equipos en la misma red local, el
sobrecosto fijo debería ser menor (ruta DIRECT y latencia de pocos ms), y el
cruce, más bajo.
