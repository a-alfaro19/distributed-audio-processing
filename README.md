# distributed-audio-processing

Sistema distribuido en C para procesamiento de audio con MPI y TCP/IP, incluyendo servidor/clúster, cliente WAV con cifrado XOR y utilidades de análisis de audio.

Para probar todo el sistema en una sola PC con Linux (cliente, clúster, driver y matriz), ver [docs/prueba_flujo_completo.md](docs/prueba_flujo_completo.md).

---

## Servidor y clúster MPI (`feature/server-cluster`)

### 1. Compilar y ejecutar el servidor

En una terminal:

```bash
make run-server
```

### 2. Ejecutar el cliente de prueba (`dummy_client`)

En otra terminal:

```bash
gcc -Wall -Wextra -std=gnu99 -Iinclude dummy_client.c \
  build/lib/libcrypto.a build/lib/libcommon.a \
  -o bin/dummy_client -lm
. ./.env
./bin/dummy_client
```

### Nota de limpieza

Se recomienda limpiar artefactos previos antes de compilar o ejecutar:

```bash
make clean
```

### Bandas del servidor (una por columna de la matriz 8x8)

Cada trabajador divide el espectro en 8 bandas, definidas por `band_edges_hz`
en `config/audio.config`. Cada banda se dibuja como una columna con alturas
de 0 a 8:

| Columna | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|
| Hz | 20–60 | 60–120 | 120–250 | 250–500 | 500–1k | 1k–2k | 2k–6k | 6k–20k |

**Importante:** Mantener 250 Hz y 2000 Hz como bordes. La relación graves/agudos que usa
el clasificador suma las bandas que quedan completas por debajo de 250 Hz y
por encima de 2 kHz.

Prueba sin MPI ni hardware (requiere `libfftw3-dev`):

```bash
make probar-bandas-servidor
```

### Reparto del audio entre nodos

El maestro reparte el audio con `calculate_fragments_metadata`
(`src/server/audio_fragments.c`). Cada fragmento, salvo el último, tiene un
número entero de muestras. Si un nodo empezara a mitad de una muestra de
16 bits, leería los bytes corridos y analizaría ruido. El último fragmento
se queda con lo que sobre.

```bash
make probar-fragmentos
```

### Un cuadro por ventana FFT

Cada nodo analiza su fragmento en ventanas de 2048 muestras con 50 % de
solapamiento, así que empieza una ventana nueva cada 1024 muestras
(~23 ms a 44.1 kHz). Cada ventana da un cuadro: las 8 alturas de la matriz.

1. Cada nodo devuelve dos cosas: un resumen (`AudioFrameResult`, para el
   clasificador) y las alturas de todas sus ventanas (`AudioWindowFrames`).
2. El maestro junta las alturas con `MPI_Gather` (cuántos bytes manda cada
   nodo) y `MPI_Gatherv` (los datos), en orden de rank. Ese también es el
   orden en el tiempo, porque el rank *i* analizó el fragmento *i*.
3. `led_matrix_display_stream` muestra los cuadros en orden, uno cada
   `hop / sample_rate`. Espera hasta el instante exacto de cada cuadro, así
   el tiempo de envío por USB no se acumula y la matriz no se atrasa respecto
   al audio. El BPM solo ajusta cómo bajan las barras entre cuadros
   (`SET_TIMING` del firmware).

**Importante:** Los pasos 1 y 2 son colectivas de MPI: maestro y trabajadores tienen que
llamarlas en el mismo orden (`gather_window_frames` en `master.c` y
`send_window_frames` en `worker.c`). Si no, el clúster se queda colgado.

## Cliente y cifrado de WAV

| Archivo | Qué hace |
| --- | --- |
| `src/client/cliente.c` | Abre el WAV, revisa la firma RIFF/WAVE y envía el tamaño y el audio por bloques. |
| `src/client/cifrado.c` | Aplica XOR con la clave que recibe. La misma función sirve para descifrar. |
| `include/client/cifrado.h` | Declara la función de cifrado para que la puedan usar otros módulos. |
| `pruebas/receptor_prueba.py` | Recibe un archivo en la misma máquina y guarda el WAV recuperado. |

### Probar en Linux

Desde esta carpeta, ejecutá `make`. Usá cualquier WAV con encabezado RIFF/WAVE. En el ejemplo se llama `audio.wav`.

En la primera terminal:

```bash
export AUDIO_XOR_KEY='clave-demo'
python3 pruebas/receptor_prueba.py 5000 recuperado.wav
```

En la segunda terminal, desde la misma carpeta:

```bash
export AUDIO_XOR_KEY='clave-demo'
./cliente 127.0.0.1 5000 audio.wav
```

Cuando el receptor muestre «WAV recuperado», compará los archivos:

```bash
cmp audio.wav recuperado.wav && echo "Archivos idénticos"
```

## Analisis de audio para la matriz de 8 x 8

El modulo recibe entre 1 y 2048 muestras PCM mono de 16 bits y su frecuencia
de muestreo. Aplica Hann y una FFT de 2048 puntos. Agrupa la energia por
frecuencia y entrega ocho alturas de 0 a 8.

| Columna | Rango o dato |
| --- | --- |
| 1 | 20 a 100 Hz |
| 2 | 100 a 250 Hz |
| 3 | 250 a 500 Hz |
| 4 | 500 a 1000 Hz |
| 5 | 1000 a 2000 Hz |
| 6 | 2000 a 6000 Hz |
| 7 | 6000 a 20000 Hz |
| 8 | Volumen general (RMS) |

Cada rango empieza en su limite inferior y llega hasta el comienzo de la
siguiente banda. Se usa una escala fija de -48 a 0 dBFS y se redondea al
nivel mas cercano. Las alturas se pueden comparar de una ventana a otra.

### Prueba local

Desde esta carpeta:

```bash
make probar-fft
```

La prueba genera silencio y un tono por banda. Para 440 Hz debe destacar
la tercera columna entre las siete bandas. La octava tambien puede
encenderse porque representa el volumen total.

### Probar el WAV recuperado

Desde esta carpeta, inicia el receptor en una terminal:

```bash
AUDIO_XOR_KEY=clave-demo python3 pruebas/receptor_prueba.py 5000 recuperado.wav
```

Cuando el receptor este escuchando, envia el WAV desde otra terminal:

```bash
make cliente prueba_wav
AUDIO_XOR_KEY=clave-demo ./cliente 127.0.0.1 5000 cancion_prueba.wav
```

Cuando aparezca el mensaje de WAV recuperado, compara los archivos y corre
el analisis:

```bash
cmp cancion_prueba.wav recuperado.wav && ./prueba_wav recuperado.wav
```

## Matriz 8x8 y libaudio.a

`libaudio.a` es el único módulo que accede al driver (`/dev/matriz8x8`, enlace al `/dev/audiousbN` que crea el driver). Conexiones, alimentación, firmware de la Pico y puesta en marcha: [docs/hardware/matriz.md](docs/hardware/matriz.md). Pasos para probar el driver en Linux: [docs/hardware/prueba_driver_linux.md](docs/hardware/prueba_driver_linux.md).

```bash
make libaudio          # build/lib/libaudio.a
make probar-libaudio   # prueba sin hardware
make demo-matriz       # bin/demo_matriz, requiere la matriz conectada
```

Durante la reproducción del servidor, los patrones aceptados por la matriz se
guardan como PNG en `captures/`. Las capturas se numeran en páginas de hasta 256
cuadros para facilitar su visualización. Las imágenes representan los niveles
objetivo enviados al driver, no la atenuación física entre refrescos. El WAV
recibido, ya descifrado, también se conserva en `captures/` y se reproduce en
paralelo con la matriz. El servidor requiere los headers de desarrollo de libpng
(`libpng-dev`) y ALSA (`libasound2-dev`).
