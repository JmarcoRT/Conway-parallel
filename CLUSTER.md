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
git clone -b feat/cluster-benchmark-performance \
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
feat/cluster-benchmark-performance && git pull` y vuelve a compilar. Todos los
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

Variables de entorno del **servidor** (rank 0 las decide para todo el grupo):

| Variable | Defecto | Efecto |
|---|---|---|
| `CONWAY_CLUSTER_HALO_DEPTH` | `16` | Halos profundos: intercambia k filas cada k generaciones (una sola latencia de red por cada k generaciones, ~3 % de cómputo extra). `0` = algoritmo original (dos `Sendrecv` por generación). |
| `CONWAY_CLUSTER_BENCH_DIAG` | sin definir | `1` escribe en el log del servidor los tiempos de cada etapa y una línea `resumen` por rank con `compute_ms` y `halo_ms`. |
| `CONWAY_CLUSTER_BENCH_WINDOW` | `8` | Bloques de 4 KiB por ventana en el reparto/recolección. |
| `CONWAY_CLUSTER_BENCH_TIMEOUT` | `1800` | Plazo (s) de cada orden de Benchmark. |

El reparto inicial y la recolección final viajan empaquetados a 1 bit por
celda (8 veces menos datos). Cómo leer el `resumen` por rank: un nodo lento
muestra `compute_ms_por_gen` alto y sus vecinos lo ven como `halo_ms`; si todos
tienen `halo_ms` alto con cómputo bajo, el límite es la red.

### Barrido para hallar el cruce con 4 nodos

Con `CONWAY_CLUSTER_BENCH_DIAG=1`, 200 generaciones y 3 muestras, comparar
secuencial frente a `mpi-distributed:4` para N = 1000, 1500, 2000, 3000, 4000,
6000 y 8000 (límite: 64 M celdas). Repetir con `CONWAY_CLUSTER_HALO_DEPTH=0` y
con el valor por defecto. El cruce es el menor N con speedup > 1.
