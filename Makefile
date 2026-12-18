CC = gcc
CFLAGS = -Wall -Wextra -pedantic -std=c11
LDFLAGS = -lrt -pthread

all: gestor_energia simulador_postos_carregamento

gestor_energia: gestor_energia.c common.h
	$(CC) $(CFLAGS) -o $@ gestor_energia.c $(LDFLAGS)

simulador_postos_carregamento: simulador_postos_carregamento.c common.h
	$(CC) $(CFLAGS) -o $@ simulador_postos_carregamento.c $(LDFLAGS)

clean:
	rm -f gestor_energia simulador_postos_carregamento

.PHONY: all clean
