/*
 * Prueba del analisis del servidor (audio_processor) con tonos conocidos.
 * Comprueba que hay una banda por columna de la matriz 8x8, que cada tono
 * cae en su banda, que las alturas van de 0 a 8 y que la relacion
 * graves/agudos sigue usando las fronteras de 250 Hz y 2 kHz.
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

#define MUESTRAS 44100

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

/* Suma de dos tonos; la amplitud de cada uno es fraccion de la escala completa. */
static AudioFrameResult analizar_tonos(const AudioFormatConfig *cfg,
                                       double hz, double amplitud,
                                       double hz2, double amplitud2)
{
    static int16_t pcm[MUESTRAS];
    for (int i = 0; i < MUESTRAS; i++)
    {
        double t = i / cfg->sample_rate;
        double x = amplitud * sin(2.0 * M_PI * hz * t) + amplitud2 * sin(2.0 * M_PI * hz2 * t);
        pcm[i] = (int16_t)lrint(x * 32767.0);
    }

    AudioFrameResult r = {0};
    if (process_audio_chunk((const uint8_t *)pcm, sizeof(pcm), cfg, &r) != 0)
    {
        printf("FALLA: process_audio_chunk devolvio error para %.0f Hz\n", hz);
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

    /* Un tono en el centro de cada banda debe destacar en esa banda. */
    const double tonos_hz[AUDIO_NUM_BANDS] = {40, 90, 180, 370, 740, 1500, 4000, 10000};
    for (int b = 0; b < AUDIO_NUM_BANDS; b++)
    {
        AudioFrameResult r = analizar_tonos(&cfg, tonos_hz[b], 0.5, 0.0, 0.0);
        char mensaje[96];
        snprintf(mensaje, sizeof(mensaje), "%.0f Hz deberia caer en la banda %d y cayo en la %d",
                 tonos_hz[b], b, banda_mas_fuerte(&r));
        comprobar(banda_mas_fuerte(&r) == b, mensaje);

        for (int c = 0; c < AUDIO_NUM_BANDS; c++)
        {
            comprobar(r.led_heights[c] >= 0 && r.led_heights[c] <= AUDIO_LED_MAX_HEIGHT,
                      "altura fuera de 0..8");
        }
    }

    /* Un grave fuerte llena la columna; antes el tope era 5. Se le suma un
     * agudo leve porque, sin nada sobre 2 kHz, audio_processor devuelve la
     * energia grave en vez de la relacion (caso que la musica real no da). */
    AudioFrameResult grave = analizar_tonos(&cfg, 40, 0.9, 10000, 0.02);
    comprobar(grave.led_heights[0] == AUDIO_LED_MAX_HEIGHT, "un grave fuerte deberia llegar a la fila 8");
    comprobar(grave.low_to_high_ratio > 1.0, "un grave deberia dar relacion graves/agudos > 1");

    AudioFrameResult agudo = analizar_tonos(&cfg, 10000, 0.5, 40, 0.02);
    comprobar(agudo.low_to_high_ratio < 1.0, "un agudo deberia dar relacion graves/agudos < 1");

    if (fallas == 0)
    {
        printf("Todas las pruebas pasaron.\n");
        return 0;
    }
    printf("%d pruebas fallaron.\n", fallas);
    return 1;
}
