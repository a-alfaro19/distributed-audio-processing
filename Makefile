# ==========================================
# Root Makefile for Distributed Audio Processing
# ==========================================

# Compiler
CC = gcc
AR = ar

# Flags
ARFLAGS = rcs
CFLAGS = -Wall -Wextra -std=gnu99 -Iinclude

# Client-specific flags
CLIENT_CPPFLAGS = -Iinclude -Iinclude/client -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64
CLIENT_CFLAGS = -std=c11 -Wall -Wextra -O2
CLIENT_HOST ?= 127.0.0.1
CLIENT_PORT ?= 8080
CLIENT_WAV ?=

# Directories
BIN_DIR = bin
BUILD_DIR = build
SERVER_DIR = src/server
CLIENT_TARGET = $(BIN_DIR)/cliente
CLIENT_OBJS = $(BUILD_DIR)/client/cliente.o $(BUILD_DIR)/client/cifrado.o

# Library paths
COMMON_LIB = $(BUILD_DIR)/lib/libcommon.a
CRYPTO_LIB = $(BUILD_DIR)/lib/libcrypto.a
AUDIO_LIB = $(BUILD_DIR)/lib/libaudio.a

# Common module
COMMON_SRCS = $(wildcard src/common/*.c)
COMMON_OBJS = $(patsubst src/common/%.c, $(BUILD_DIR)/lib/common/%.o, $(COMMON_SRCS))

# Crypto module
CRYPTO_SRCS = $(wildcard src/crypto/*.c)
CRYPTO_OBJS = $(patsubst src/crypto/%.c, $(BUILD_DIR)/lib/crypto/%.o, $(CRYPTO_SRCS))

.PHONY: all libs libaudio probar-libaudio demo-matriz server run-server probar-bandas-servidor probar-fragmentos client run-client cliente probar-fft clean clean-server

# Default target: compile everything essential
all: libs libaudio server cliente

# Build reusable libraries
libs: $(COMMON_LIB) $(CRYPTO_LIB)

# ==========================================
# Shared Static Libraries
# ==========================================
$(COMMON_LIB): $(COMMON_OBJS)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^

$(CRYPTO_LIB): $(CRYPTO_OBJS)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^

$(BUILD_DIR)/lib/common/%.o: src/common/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/lib/crypto/%.o: src/crypto/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ==========================================
# libaudio.a: unico acceso al driver de la matriz 8x8
# ==========================================
libaudio: $(AUDIO_LIB)

$(AUDIO_LIB): $(BUILD_DIR)/lib/audio/libaudio.o
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^

$(BUILD_DIR)/lib/audio/libaudio.o: src/lib/libaudio.c include/lib/libaudio.h src/driver/audiousb_ioctl.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Prueba sin hardware: valida argumentos usando /dev/null como dispositivo.
probar-libaudio: $(BIN_DIR)/probar_libaudio
	./$(BIN_DIR)/probar_libaudio

$(BIN_DIR)/probar_libaudio: pruebas/probar_libaudio.c $(AUDIO_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(AUDIO_LIB) -o $@

# Demo con la matriz conectada (requiere el driver cargado).
demo-matriz: $(BIN_DIR)/demo_matriz

$(BIN_DIR)/demo_matriz: pruebas/demo_matriz.c $(AUDIO_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(AUDIO_LIB) -o $@

# ==========================================
# Server / MPI Cluster Rules
# ==========================================
server: libs libaudio
		@mkdir -p $(BIN_DIR)
		@mkdir -p $(BUILD_DIR)/server
		$(MAKE) -C $(SERVER_DIR)

run-server: server
	$(MAKE) -C $(SERVER_DIR) run

# Prueba sin MPI: reparto del audio en fragmentos con muestras completas.
probar-fragmentos: $(BIN_DIR)/probar_fragmentos
	./$(BIN_DIR)/probar_fragmentos

$(BIN_DIR)/probar_fragmentos: pruebas/probar_fragmentos.c src/server/audio_fragments.c include/server/audio_fragments.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Iinclude/server pruebas/probar_fragmentos.c src/server/audio_fragments.c -o $@

# Prueba sin MPI: tonos conocidos contra las 8 bandas del analisis del servidor.
probar-bandas-servidor: $(BIN_DIR)/probar_bandas_servidor
	AUDIO_CONFIG_PATH=config/audio.config ./$(BIN_DIR)/probar_bandas_servidor

$(BIN_DIR)/probar_bandas_servidor: pruebas/probar_bandas_servidor.c src/server/audio_processor.c src/server/audio_config.c $(COMMON_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Iinclude/server pruebas/probar_bandas_servidor.c src/server/audio_processor.c src/server/audio_config.c $(COMMON_LIB) $(LDFLAGS) -lfftw3 -lm -o $@

# ==========================================
# Client & Local Audio Tests Rules
# ==========================================
client: cliente

# Build the client executable from objects under build/client.
cliente: $(CLIENT_TARGET)

run-client: cliente
	@test -n "$(CLIENT_WAV)" || { echo "Uso: make run-client CLIENT_WAV=ruta/al/audio.wav [CLIENT_HOST=127.0.0.1] [CLIENT_PORT=8080]" >&2; exit 2; }
	@if [ -f .env ]; then set -a; . ./.env; set +a; fi; \
		./$(CLIENT_TARGET) "$(CLIENT_HOST)" "$(CLIENT_PORT)" "$(CLIENT_WAV)"

$(CLIENT_TARGET): $(CLIENT_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CLIENT_OBJS) $(LDFLAGS) -o $@

$(BUILD_DIR)/client/cliente.o: src/client/cliente.c include/crypto/cifrado.h
	@mkdir -p $(dir $@)
	$(CC) $(CLIENT_CPPFLAGS) $(CLIENT_CFLAGS) -c $< -o $@

$(BUILD_DIR)/client/cifrado.o: src/crypto/cifrado.c include/crypto/cifrado.h
	@mkdir -p $(dir $@)
	$(CC) $(CLIENT_CPPFLAGS) $(CLIENT_CFLAGS) -c $< -o $@

probar-fft: prueba_fft
	./prueba_fft

# Comprueba las bandas de frecuencia con tonos conocidos.
prueba_fft: pruebas/probar_fft.c src/client/analisis_audio.c include/client/analisis_audio.h
	$(CC) $(CLIENT_CPPFLAGS) $(CLIENT_CFLAGS) pruebas/probar_fft.c src/client/analisis_audio.c $(LDFLAGS) -lm -o $@

# Lee un WAV PCM16 y muestra ocho alturas por ventana.
prueba_wav: pruebas/probar_wav.c src/client/analisis_audio.c include/client/analisis_audio.h
	$(CC) $(CLIENT_CPPFLAGS) $(CLIENT_CFLAGS) pruebas/probar_wav.c src/client/analisis_audio.c $(LDFLAGS) -lm -o $@

# ==========================================
# Global Cleanup
# ==========================================
clean:
	@echo "Cleaning binaries and objects..."
	rm -rf $(BIN_DIR)/* $(BUILD_DIR)/*
	rm -f prueba_fft prueba_wav
