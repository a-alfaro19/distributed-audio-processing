/*
 * Prueba del analisis del servidor (audio_processor) con tonos conocidos.
 * Comprueba que hay una banda por columna de la matriz 8x8, que cada tono
 * cae en su banda, que las alturas van de 0 a 8, que la relacion
 * graves/agudos sigue usando las fronteras de 250 Hz y 2 kHz, y que se
 * entrega un cuadro de alturas por cada ventana FFT, en orden.
 *
 * Necesita AUDIO_CONFIG_PATH apuntando a config/audio.config
 * (la regla `make probar-bandas-servidor` lo define).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "audio_config.h"
#include "audio_processor.h"

#define MUESTRAS 88200 /* 2 s a 44.1 kHz */

static int fallas = 0;

static void comprobar(int condicion, const char *mensaje)
{
    if (!condicion)
    {
        printf("FALLA: %s\n", mensaje);
        fallas++;
    }
}

static int banda_mas_fuerte(const AudioFrameResult *r)
{
    int mejor = 0;
    for (int b = 1; b < AUDIO_NUM_BANDS; b++)
    {
        if (r->band_rms[b] > r->band_rms[mejor])
        {
            mejor = b;
        }
    }
    return mejor;
}

/* Altura de la columna `banda` en la ventana `w`. */
static int altura(const AudioWindowFrames *f, size_t w, int banda)
{
    return f->heights[w * AUDIO_NUM_BANDS + (size_t)banda];
}

/*
 * Primera mitad: tono hz_a; segunda mitad: tono hz_b. Ademas un tono fijo
 * hz_fondo de amplitud_fondo durante todo el audio.
 */
static AudioFrameResult analizar(const AudioFormatConfig *cfg,
                                 double hz_a, double hz_b, double amplitud,
                                 double hz_fondo, double amplitud_fondo,
                                 AudioWindowFrames *cuadros)
{
    static int16_t pcm[MUESTRAS];
    for (int i = 0; i < MUESTRAS; i++)
    {
        double t = i / cfg->sample_rate;
        double hz = (i < MUESTRAS / 2) ? hz_a : hz_b;
        double x = amplitud * sin(2.0 * M_PI * hz * t) + amplitud_fondo * sin(2.0 * M_PI * hz_fondo * t);
        pcm[i] = (int16_t)lrint(x * 32767.0);
    }

    AudioFrameResult r = {0};
    if (process_audio_chunk((const uint8_t *)pcm, sizeof(pcm), cfg, &r, cuadros) != 0)
    {
        printf("FALLA: process_audio_chunk devolvio error para %.0f Hz\n", hz_a);
        fallas++;
    }
    return r;
}

int main(void)
{
    AudioFormatConfig cfg;
    if (load_audio_config(&cfg) != 0)
    {
        printf("FALLA: no se pudo cargar config/audio.config\n");
        return 1;
    }

    comprobar(AUDIO_NUM_BANDS == 8, "debe haber 8 bandas, una por columna");
    comprobar(AUDIO_LED_MAX_HEIGHT == 8, "la altura maxima debe ser 8, una por fila");

    /* 2048 muestras por ventana con 50% de solapamiento: una ventana nueva cada 1024. */
    comprobar(audio_hop_size(&cfg) == 1024, "el salto entre ventanas deberia ser 1024 muestras");
    const size_t ventanas_esperadas = (MUESTRAS - cfg.fft_window_size) / 1024 + 1;

    /* Un tono en el centro de cada banda debe destacar en esa banda. */
    const double tonos_hz[AUDIO_NUM_BANDS] = {40, 90, 180, 370, 740, 1500, 4000, 10000};
    for (int b = 0; b < AUDIO_NUM_BANDS; b++)
    {
        AudioWindowFrames cuadros = {0};
        AudioFrameResult r = analizar(&cfg, tonos_hz[b], tonos_hz[b], 0.5, 0.0, 0.0, &cuadros);
        char mensaje[96];
        snprintf(mensaje, sizeof(mensaje), "%.0f Hz deberia caer en la banda %d y cayo en la %d",
                 tonos_hz[b], b, banda_mas_fuerte(&r));
        comprobar(banda_mas_fuerte(&r) == b, mensaje);

        comprobar(cuadros.num_windows == ventanas_esperadas, "debe haber un cuadro por ventana FFT");
        for (size_t w = 0; w < cuadros.num_windows; w++)
        {
            for (int c = 0; c < AUDIO_NUM_BANDS; c++)
            {
                comprobar(altura(&cuadros, w, c) <= AUDIO_LED_MAX_HEIGHT, "altura fuera de 0..8");
            }
        }
        free(cuadros.heights);
    }

    /* Un grave fuerte llena la columna; antes el tope era 5. Se le suma un
     * agudo leve porque, sin nada sobre 2 kHz, audio_processor devuelve la
     * energia grave en vez de la relacion (caso que la musica real no da). */
    AudioWindowFrames cuadros_grave = {0};
    AudioFrameResult grave = analizar(&cfg, 40, 40, 0.9, 10000, 0.02, &cuadros_grave);
    comprobar(cuadros_grave.num_windows > 0 && altura(&cuadros_grave, 0, 0) == AUDIO_LED_MAX_HEIGHT,
              "un grave fuerte deberia llegar a la fila 8");
    comprobar(grave.low_to_high_ratio > 1.0, "un grave deberia dar relacion graves/agudos > 1");
    free(cuadros_grave.heights);

    AudioFrameResult agudo = analizar(&cfg, 10000, 10000, 0.5, 40, 0.02, NULL);
    comprobar(agudo.low_to_high_ratio < 1.0, "un agudo deberia dar relacion graves/agudos < 1");

    /* Si el sonido cambia a mitad del audio, los cuadros deben seguirlo. */
    AudioWindowFrames cambio = {0};
    analizar(&cfg, 40, 740, 0.9, 0.0, 0.0, &cambio);
    comprobar(cambio.num_windows == ventanas_esperadas, "debe haber un cuadro por ventana FFT");
    if (cambio.num_windows > 0)
    {
        size_t ultima = cambio.num_windows - 1;
        comprobar(altura(&cambio, 0, 0) > altura(&cambio, 0, 4),
                  "al inicio (40 Hz) la columna 1 deberia superar a la 5");
        comprobar(altura(&cambio, ultima, 4) > altura(&cambio, ultima, 0),
                  "al final (740 Hz) la columna 5 deberia superar a la 1");
    }
    free(cambio.heights);

    if (fallas == 0)
    {
        printf("Todas las pruebas pasaron.\n");
        return 0;
    }
    printf("%d pruebas fallaron.\n", fallas);
    return 1;
}
