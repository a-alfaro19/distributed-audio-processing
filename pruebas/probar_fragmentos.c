/*
 * Prueba del reparto del audio entre nodos (audio_fragments).
 * Cada fragmento, salvo el ultimo, debe tener un numero entero de muestras:
 * si un nodo empieza a mitad de una muestra de 16 bits, lee los bytes
 * corridos y analiza ruido.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "audio_fragments.h"

static int fallas = 0;

static void comprobar(int condicion, const char *mensaje)
{
    if (!condicion)
    {
        printf("FALLA: %s\n", mensaje);
        fallas++;
    }
}

static void probar_reparto(uint64_t total, int nodos, size_t bytes_por_muestra)
{
    const uint64_t primer_offset = 8;
    int *cuentas = NULL;
    int *desplazamientos = NULL;
    uint64_t *offsets = NULL;
    char msg[128];

    if (calculate_fragments_metadata(total, nodos, bytes_por_muestra, primer_offset,
                                     &cuentas, &desplazamientos, &offsets) != 0)
    {
        snprintf(msg, sizeof(msg), "reparto de %llu bytes en %d nodos devolvio error",
                 (unsigned long long)total, nodos);
        comprobar(0, msg);
        return;
    }

    uint64_t suma = 0;
    for (int i = 0; i < nodos; i++)
    {
        snprintf(msg, sizeof(msg), "%llu bytes, %d nodos, %zu B/muestra: nodo %d",
                 (unsigned long long)total, nodos, bytes_por_muestra, i);

        if (i < nodos - 1)
        {
            comprobar(cuentas[i] % (int)bytes_por_muestra == 0, msg);
        }
        comprobar(desplazamientos[i] == (int)suma, msg);
        comprobar(offsets[i] == primer_offset + suma, msg);
        suma += (uint64_t)cuentas[i];
    }
    snprintf(msg, sizeof(msg), "%llu bytes en %d nodos: la suma no cubre todo el audio",
             (unsigned long long)total, nodos);
    comprobar(suma == total, msg);

    free(cuentas);
    free(desplazamientos);
    free(offsets);
}

int main(void)
{
    probar_reparto(1001, 3, 2);   /* total impar */
    probar_reparto(1000, 3, 2);   /* 1000/3 = 333, impar */
    probar_reparto(4410000, 4, 2);
    probar_reparto(1003, 3, 4);   /* estereo de 16 bits */
    probar_reparto(5, 3, 2);      /* menos muestras que nodos */

    int *c = NULL, *d = NULL;
    uint64_t *o = NULL;
    comprobar(calculate_fragments_metadata(1000, 0, 2, 8, &c, &d, &o) != 0, "0 nodos debe fallar");
    comprobar(calculate_fragments_metadata(0, 3, 2, 8, &c, &d, &o) != 0, "0 bytes debe fallar");
    comprobar(calculate_fragments_metadata(1000, 3, 0, 8, &c, &d, &o) != 0, "0 B/muestra debe fallar");

    if (fallas == 0)
    {
        printf("Todas las pruebas pasaron.\n");
        return 0;
    }
    printf("%d pruebas fallaron.\n", fallas);
    return 1;
}
