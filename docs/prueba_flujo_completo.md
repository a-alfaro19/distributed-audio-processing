# Probar el flujo completo del proyecto en Linux

Guía para probar todo el sistema en **una sola PC con Linux**: cliente, clúster MPI, análisis, clasificación, `libaudio.a`, driver, firmware y matriz 8x8.

MPI no necesita varias máquinas. `mpirun -np 3` abre el maestro y dos trabajadores como tres procesos en la misma PC, y se comunican igual que por red. El `hostfile` del repo ya trae `localhost slots=3`.

## Qué se prueba

```
cliente --TCP 8080, WAV cifrado--> maestro (rank 0) --MPI--> trabajadores (rank 1, 2)
                                       |   reparte, descifra, FFT por ventana, 8 bandas
                                       |<--MPI-- resumen + alturas de cada ventana
                                       |   clasifica (voz, música, ruido, silencio)
                                       v
                                  libaudio.a --ioctl/write--> driver audiousb --USB--> Pico W --> MAX7219 --> matriz 8x8
```

La guía avanza por partes. Si algo falla, el paso donde falla dice qué pieza revisar.

| Parte | Qué cubre | Necesita la matriz |
|---|---|---|
| 1 | Instalar dependencias y preparar el repo | No |
| 2 | Pruebas automáticas | No |
| 3 | Flujo cliente → clúster sin matriz | No |
| 4 | Firmware, driver y `libaudio.a` | Sí |
| 5 | Flujo completo con la matriz | Sí |

## 1. Preparar el entorno

### 1.1 Dependencias

```bash
sudo apt install build-essential linux-headers-$(uname -r) usbutils \
                 openmpi-bin libopenmpi-dev libfftw3-dev python3 ffmpeg
```

### 1.2 Clonar en una ruta sin espacios

Kbuild (el driver) y varias reglas del `Makefile` fallan si la ruta tiene espacios, por ejemplo `Proyecto 2/`.

```bash
git clone https://github.com/a-alfaro19/distributed-audio-processing.git ~/dap
cd ~/dap
git checkout development
```

### 1.3 Variables de entorno

El servidor y el cliente leen la clave XOR y la ruta de la configuración desde `.env`. Git ignora ese archivo, así que hay que crearlo en cada máquina:

```bash
cat > .env <<EOF
export AUDIO_XOR_KEY='clave-prueba'
export AUDIO_CONFIG_PATH='$PWD/config/audio.config'
EOF
cat .env
```

`AUDIO_CONFIG_PATH` tiene que ser una ruta **absoluta**: `make run-server` corre el servidor desde `src/server`, así que una ruta relativa no se encuentra.

### 1.4 Compilar

```bash
make clean
make all
```

**Esperado:** se generan `bin/server`, `bin/cliente` y las bibliotecas en `build/lib/` (`libcommon.a`, `libcrypto.a`, `libaudio.a`). El único warning conocido es `unused parameter 'num_bins'` en `src/server/fft_processor.c`, un archivo que no se usa.

## 2. Pruebas automáticas (sin MPI ni hardware)

```bash
make probar-bandas-servidor
make probar-fragmentos
make probar-libaudio
make probar-fft
```

**Esperado:** cada una termina con `Todas las pruebas pasaron.` (la última con `Pruebas de FFT 8 x 8 correctas.`).

| Prueba | Qué comprueba |
|---|---|
| `probar-bandas-servidor` | 8 bandas, alturas de 0 a 8, cada tono en su columna, relación graves/agudos, un cuadro por ventana FFT en orden |
| `probar-fragmentos` | El maestro reparte el audio en fragmentos con muestras completas |
| `probar-libaudio` | `libaudio.a` valida sus argumentos (usa `/dev/null` como dispositivo) |
| `probar-fft` | El análisis del cliente (`analisis_audio.c`) con tonos conocidos |

## 3. Flujo cliente → clúster, sin matriz

### 3.1 Audios de prueba

El servidor espera WAV **PCM de 16 bits, mono, 44.1 kHz** (lo fija `config/audio.config`). Todavía no lee el formato del encabezado del WAV, así que un audio en otro formato se analiza mal sin dar error.

**Barrido por columnas** (8 s, una columna por segundo de izquierda a derecha):

```bash
python3 pruebas/generar_barrido.py barrido.wav
```

**Silencio** (3 s):

```bash
ffmpeg -f lavfi -i anullsrc=r=44100:cl=mono -t 3 -c:a pcm_s16le silencio.wav
```

**Una canción cualquiera**, convertida al formato correcto:

```bash
ffmpeg -i cancion_original.mp3 -ac 1 -ar 44100 -c:a pcm_s16le cancion.wav
```

### 3.2 Correr el servidor y el cliente

Abre dos terminales en `~/dap`.

Terminal 1, el servidor (maestro y dos trabajadores):

```bash
make run-server
```

Espera a ver `[SocketServer][INFO] Waiting for incoming client connection`.

Terminal 2, el cliente:

```bash
make run-client CLIENT_WAV=barrido.wav
```

El servidor atiende **un solo cliente** y termina. Para probar otro audio, vuelve a correr `make run-server`.

### 3.3 Qué revisar

**En el cliente:**

```
Enviados 705644 bytes del WAV a 127.0.0.1:8080.
```

**En el servidor**, en este orden:

```
[SocketServer][INFO] Client successfully connected
[SocketServer][INFO] Successfully received 8 bytes
[SocketServer][INFO] Successfully received 705644 bytes
[Master][INFO] Summary | Class: MUSIC | BPM: 134.5 | RMS: 0.1853 | Centroid: 2499.0 Hz | Refresh: 100.0 ms | Decay: 0.14
[MatrixDisplay][INFO] Playing 339 frames, one every 23.2 ms
[MatrixDisplay][WARN] LED matrix unavailable: No such file or directory
```

- `received 8 bytes`: el tamaño del archivo, cifrado. Si el número de bytes de audio no coincide con el del cliente, la clave o la red están mal.
- `Class`: la clasificación. Con `silencio.wav` debe salir `SILENCE`.
- `Playing N frames, one every 23.2 ms`: un cuadro por ventana FFT. N debe dar aproximadamente la duración del audio: 339 × 23.2 ms ≈ 7.9 s para el barrido de 8 s. Si N es igual al número de procesos (3), el servidor es una versión vieja que repite un cuadro por nodo.
- `LED matrix unavailable`: es normal en esta parte, porque la matriz no está conectada.

La línea `Summary` cambia con cada audio; los valores de arriba son los del barrido.

## 4. Hardware: firmware, driver y `libaudio.a`

Esta parte está detallada en [hardware/prueba_driver_linux.md](hardware/prueba_driver_linux.md), y el cableado en [hardware/matriz.md](hardware/matriz.md). Resumen de los pasos:

1. **Firmware.** En Arduino IDE, con *USB Stack = Adafruit TinyUSB*, carga `src/firmware/pico_matriz/pico_matriz.ino`. **Esperado:** un corazón en la matriz al conectar la Pico.
2. **USB.** `lsusb -d 2e8a:4001` muestra la Pico.
3. **Driver.**
   ```bash
   cd src/driver
   make
   sudo insmod audiousb.ko
   ```
4. **Regla udev** (una sola vez). Da permisos sin `sudo` y crea el enlace fijo `/dev/matriz8x8`, que es la ruta que usa `libaudio.a`:
   ```bash
   echo 'SUBSYSTEM=="usbmisc", KERNEL=="audiousb[0-9]*", MODE="0666", SYMLINK+="matriz8x8"' | sudo tee /etc/udev/rules.d/99-audiousb.rules
   sudo udevadm control --reload && sudo udevadm trigger
   ls -l /dev/matriz8x8
   ```
5. **Driver solo:** `./test_audiousb` (desde `src/driver`).
6. **`libaudio.a`:** desde la raíz, `make demo-matriz && ./bin/demo_matriz`.

**Esperado:** los pasos 5 y 6 muestran en la matriz lo que describe la guía del driver (escaleras, carita, corazón, barrido de LEDs). Si algo falla aquí, el problema está en el hardware o el driver, no en el servidor.

## 5. Flujo completo con la matriz

Con el driver cargado y `/dev/matriz8x8` creado, repite la parte 3.

Terminal 1:

```bash
make run-server
```

Terminal 2:

```bash
make run-client CLIENT_WAV=barrido.wav
```

**Esperado en el servidor:** lo mismo que en 3.3, pero **sin** `LED matrix unavailable`.

**Esperado en la matriz** con `barrido.wav`:

- Durante unos 8 s, la columna encendida avanza de izquierda a derecha, una por segundo.
- Al terminar, la matriz se apaga.

Con el estado actual del servidor, las barras son bajas (1 a 4 LEDs) y las columnas 7 y 8 casi no se encienden. Ver [Limitaciones conocidas](#limitaciones-conocidas).

Después prueba con `cancion.wav`. Las barras deben seguir la música: los graves a la izquierda, los agudos a la derecha.

**Desconexión en caliente:** si desconectas la Pico durante la reproducción, el servidor debe registrar `Device disconnected, stopping playback` y terminar sin colgarse.

## Checklist

- [ ] `make all` sin errores
- [ ] Las 4 pruebas automáticas pasan
- [ ] Sin matriz: el servidor recibe todos los bytes, imprime `Summary` y `Playing N frames`
- [ ] `silencio.wav` se clasifica como `SILENCE`
- [ ] Corazón al conectar la Pico
- [ ] `test_audiousb` y `demo_matriz` funcionan
- [ ] Con matriz: el barrido avanza de izquierda a derecha
- [ ] Con matriz: una canción mueve las barras al ritmo
- [ ] Desconectar la Pico durante la reproducción no cuelga el servidor

## Problemas comunes

- **`AUDIO_CONFIG_PATH environment variable is not set` o `Failed to open '...audio.config'`.** Falta `.env`, o la ruta es relativa. Repite el paso 1.3.
- **`Failed to bind socket to port 8080`.** Quedó un servidor anterior corriendo. Ciérralo con `pkill -f bin/server`, o espera unos segundos.
- **El cliente dice `No se pudo conectar a 127.0.0.1:8080.`** El servidor todavía no llegó a `Waiting for incoming client connection`, o terminó. Corre el cliente después de ver ese mensaje.
- **`There are not enough slots available`.** `mpirun` se corrió sin el `hostfile`. Usa `make run-server`, o agrega `--oversubscribe`.
- **`mpirun has detected an attempt to run as root`.** No corras el servidor con `sudo`. Para abrir la matriz sin root basta la regla udev del paso 4.
- **`LED matrix unavailable: Permission denied`.** Falta la regla udev, o se creó después de conectar la Pico. Desconecta y reconecta la Pico.
- **`LED matrix unavailable: No such file or directory` con la Pico conectada.** No existe `/dev/matriz8x8`: el módulo no está cargado (`lsmod | grep audiousb`) o falta la regla udev.
- **El análisis da valores raros o una clase sin sentido.** El WAV no es mono, de 16 bits o de 44.1 kHz. Conviértelo con `ffmpeg` (paso 3.1).
- **`insmod: ERROR: ... Key was rejected by service`.** Secure Boot está activo. Ver la sección de trampas de [hardware/prueba_driver_linux.md](hardware/prueba_driver_linux.md).

## Limitaciones conocidas

Están pendientes en el código del servidor y explican algunos resultados de esta guía:

- **El maestro no lee el encabezado WAV.** Los 44 bytes del encabezado se reparten y se analizan como audio, y el formato sale de `audio.config`. Por eso el silencio da un `RMS` de 0.0004 y no 0.
- **Barras bajas y columnas de agudos casi apagadas.** La energía de cada banda se promedia por cada punto de la FFT, y las bandas altas son muy anchas (6 a 20 kHz son unos 650 puntos). Hay que calibrar `band_rms_ceiling` o cambiar cómo se mide cada banda.
- **La caída de las barras no depende del BPM.** El clasificador calcula `Decay` como fracción de 0 a 1 (por ejemplo `0.14`), pero `clamp_decay_u8` en `led_matrix_display.c` la convierte directo a un entero de 0 a 255, y da 0. Con `decay = 0`, el firmware baja las barras de inmediato.
- **Unos 2 ms sin mostrar por fragmento.** Al final de cada fragmento quedan menos muestras que una ventana FFT, y no se analizan.
