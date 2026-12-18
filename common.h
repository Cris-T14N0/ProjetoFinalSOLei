#ifndef COMMON_H
#define COMMON_H

/*
 * common.h
 * Definições comuns aos dois programas do trabalho prático.
 * Aqui ficam os nomes dos canais, da memória partilhada e do semáforo,
 * bem como as estruturas de dados usadas na comunicação entre processos.
 */

/* Bibliotecas da linguagem C e do POSIX usadas nas aulas:
 * - ficheiros e descritores de entrada/saída;
 * - criação e espera de processos (fork/wait);
 * - FIFOs e memória partilhada (shm_open/mmap);
 * - semáforos, select() e sinais.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <semaphore.h>
#include <signal.h>
#include <errno.h>
#include <time.h>

/* Nomes dos FIFOs (Named Pipes) exigidos no enunciado.
 * O gestor cria estes ficheiros especiais e os postos abrem-nos para escrita.
 */
#define PIPE_CARREGAMENTO "/tmp/pipe_carregamento"
#define PIPE_ALERTAS      "/tmp/pipe_alertas"

/* Nome do objeto de memória partilhada e do semáforo com nome.
 * O semáforo protege o acesso concorrente à memória partilhada.
 */
#define SHM_NOME "/shm_postos_so"
#define SEM_NOME "/sem_postos_so"

/* Estados possíveis de um posto de carregamento. */
#define ESTADO_ATIVO       0
#define ESTADO_MANUTENCAO  1

/* Limites do simulador:
 * - MAX_POSTOS evita criar mais processos do que a tabela comporta;
 * - MAX_MSG limita o tamanho das mensagens de alerta.
 */
#define MAX_POSTOS 128
#define MAX_MSG    256

/* Duração da manutenção em segundos.
 * O enunciado pede exatamente 45 segundos, simulados com sleep().
 */
#define TEMPO_MANUTENCAO 45

/*
 * Fator de conversão por omissão:
 * 1 segundo real corresponde a 1 hora simulada.
 * O valor pode ser alterado por argumento na linha de comandos.
 */
#define FATOR_SIM_DEFAULT 1.0

/* Estado individual de cada posto, guardado na memória partilhada. */
typedef struct {
    pid_t pid;     /* Identificador do processo filho que representa o posto. */
    int estado;    /* ESTADO_ATIVO ou ESTADO_MANUTENCAO. */
    int ativo;     /* 1 se a entrada está a ser usada; 0 se estiver livre. */
} PostoInfo;

/* Estrutura principal colocada na memória partilhada. */
typedef struct {
    int n_postos;  /* Número de postos (processos filhos) criados. */

    /* Evento pendente que deve ser anunciado pelo posto "eleito":
     * o irmão ativo com o menor PID, nunca o posto que mudou de estado.
     */
    int evento_pendente;    /* 0 = sem eventos; 1 = existe um evento por reportar. */
    int evento_id;          /* Número sequencial que identifica o evento. */
    pid_t evento_pid;       /* PID do posto que sofreu a alteração de estado. */
    int evento_novo_estado; /* Estado para o qual esse posto mudou. */

    PostoInfo postos[MAX_POSTOS]; /* Tabela com o estado de todos os postos. */
} MemPartilhada;

#endif
