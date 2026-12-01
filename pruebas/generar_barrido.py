#!/usr/bin/env python3
"""Genera un WAV de prueba que recorre las 8 columnas de la matriz.

Un segundo por columna, de izquierda a derecha. Cada segundo es ruido
limitado a la banda de esa columna (suma de senos con fase aleatoria), asi
la banda se llena pareja aunque sea ancha. Los bordes de las bandas se leen
de config/audio.config (band_edges_hz).

Uso: python3 pruebas/generar_barrido.py [salida.wav] [config/audio.config]
"""
import math
import random
import struct
import sys
import wave

FRECUENCIA_MUESTREO = 44100
SEGUNDOS_POR_COLUMNA = 1
SENOS_POR_BANDA = 40
AMPLITUD = 0.6


def leer_bordes(ruta_config):
    with open(ruta_config, encoding="utf-8") as archivo:
        for linea in archivo:
            clave, _, valor = linea.partition("=")
            if clave.strip() == "band_edges_hz":
                return [float(x) for x in valor.split(",")]
    sys.exit(f"No se encontro band_edges_hz en {ruta_config}")


def segmento_de_banda(bajo, alto, generador):
    frecuencias = [bajo + (alto - bajo) * (k + 0.5) / SENOS_POR_BANDA for k in range(SENOS_POR_BANDA)]
    fases = [generador.uniform(0, 2 * math.pi) for _ in frecuencias]
    n = FRECUENCIA_MUESTREO * SEGUNDOS_POR_COLUMNA
    seg = [sum(math.sin(2 * math.pi * f * i / FRECUENCIA_MUESTREO + p) for f, p in zip(frecuencias, fases))
           for i in range(n)]
    pico = max(abs(x) for x in seg)
    return [AMPLITUD * x / pico for x in seg]


def main():
    salida = sys.argv[1] if len(sys.argv) > 1 else "barrido.wav"
    ruta_config = sys.argv[2] if len(sys.argv) > 2 else "config/audio.config"
    bordes = leer_bordes(ruta_config)

    generador = random.Random(1)
    muestras = []
    for bajo, alto in zip(bordes, bordes[1:]):
        muestras += segmento_de_banda(bajo, alto, generador)

    with wave.open(salida, "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(FRECUENCIA_MUESTREO)
        wav.writeframes(b"".join(struct.pack("<h", int(x * 32767)) for x in muestras))
    print(f"{salida} listo: {len(bordes) - 1} columnas, {SEGUNDOS_POR_COLUMNA} s cada una")


if __name__ == "__main__":
    main()
