/*
 * simulador_postos_carregamento.c
 * Programa responsável por criar e gerir os postos de carregamento.
 *
 * Uso: ./simulador_postos_carregamento <N> [fator]
 *   N     - número de postos (processos filhos) a criar
 *   fator - (opcional) horas simuladas por segundo real (por omissão 1.0)
 *
 * Técnicas usadas, conforme a matéria da disciplina:
 * - fork()/waitpid() para criar e aguardar os processos filhos;
 * - shm_open(), ftruncate() e mmap() para a memória partilhada;
 * - sem_open(), sem_wait() e sem_post() para proteger essa memória;
 * - open()/write()/close() para escrever nos FIFOs criados pelo gestor;
 * - sigaction() para terminar de forma limpa com CTRL+C.
 */

#include "common.h"

/* Sinalizador partilhado entre o pai e os filhos após fork(). */
static volatile sig_atomic_t g_terminar = 0;

/*
 * Tratador de sinal.
 * Apenas marca a terminação; a limpeza é feita no fluxo normal do programa.
 */
static void handler_sinal(int sig) {
    (void)sig;
    g_terminar = 1;
}

/*
 * Escolhe o posto "eleito" para reportar um evento.
 * Regras do enunciado:
 * 1. tem de estar ativo (não pode estar em manutenção);
 * 2. tem de ter o menor PID entre todos os postos ativos;
 * 3. nunca pode ser o posto que sofreu a alteração.
 * Devolve -1 se não existir nenhum candidato.
 * NOTA: esta função deve ser chamada com o semáforo bloqueado.
 */
static int indice_eleito(MemPartilhada *shm, pid_t pid_alvo) {
    int escolhido = -1;
    int i;

    for (i = 0; i < shm->n_postos; i++) {
        if (shm->postos[i].ativo == 0) {
            continue; /* Entrada livre. */
        }
        if (shm->postos[i].estado != ESTADO_ATIVO) {
            continue; /* Posto em manutenção não pode ser eleito. */
        }
        if (shm->postos[i].pid == pid_alvo) {
            continue; /* Quem sofreu a alteração não pode reportar. */
        }
        if (escolhido == -1 || shm->postos[i].pid < shm->postos[escolhido].pid) {
            escolhido = i; /* Mantém o ativo com menor PID. */
        }
    }
    return escolhido;
}

/*
 * Envia uma mensagem de texto para o FIFO de alertas.
 * O texto é escrito com write(), tal como é feito com ficheiros binários.
 */
static void enviar_alerta(int fd_alertas, pid_t pid_alvo, int novo_estado) {
    char msg[MAX_MSG];
    int n;

    /* A mensagem inclui o PID do posto que mudou de estado. */
    if (novo_estado == ESTADO_MANUTENCAO) {
        snprintf(msg, sizeof(msg), "O posto de carregamento %d entrou em manutenção.\n", (int)pid_alvo);
    } else {
        snprintf(msg, sizeof(msg), "O posto de carregamento %d terminou a manutenção.\n", (int)pid_alvo);
    }

    n = (int)strlen(msg);
    if (write(fd_alertas, msg, n) == -1) {
        perror("write alerta");
    }
}

/*
 * Verifica se o posto com o PID indicado está em manutenção.
 * Serve para não voltar a anunciar um evento antigo de entrada em manutenção
 * depois de o posto já ter regressado ao estado ativo.
 * NOTA: deve ser chamado com o semáforo bloqueado.
 */
static int em_manutencao(MemPartilhada *shm, pid_t pid_alvo) {
    int i;

    for (i = 0; i < shm->n_postos; i++) {
        if (shm->postos[i].ativo == 1 && shm->postos[i].pid == pid_alvo) {
            return shm->postos[i].estado == ESTADO_MANUTENCAO ? 1 : 0;
        }
    }
    return 0;
}

/*
 * Verifica se existe um evento pendente na memória partilhada.
 * Se este processo for o irmão eleito, envia o alerta e devolve 1.
 * Caso contrário, devolve 0.
 *
 * O envio é feito fora da zona crítica para não bloquear os outros postos
 * enquanto o gestor lê o FIFO de alertas.
 */
static int verificar_e_reportar(MemPartilhada *shm, sem_t *sem, int fd_alertas,
                                pid_t meu_pid, int *ultimo_evento_visto) {
    int eleito;
    int evento_id;
    pid_t pid_alvo;
    int novo_estado;
    int pendente;
    int sou_eleito = 0;

    /* Entrada na zona crítica: protege a leitura/escrita do evento partilhado. */
    if (sem_wait(sem) == -1) {
        perror("sem_wait");
        return 0;
    }

    pendente = shm->evento_pendente;
    evento_id = shm->evento_id;
    pid_alvo = shm->evento_pid;
    novo_estado = shm->evento_novo_estado;

    if (pendente == 1 && evento_id != *ultimo_evento_visto) {
        /*
         * Se o posto alterado já voltou ao estado ativo, o evento de entrada
         * deveria ter sido reportado enquanto ele estava em manutenção.
         * Não se reapresentam eventos antigos, para não duplicar alertas.
         */
        if (novo_estado == ESTADO_MANUTENCAO && !em_manutencao(shm, pid_alvo)) {
            *ultimo_evento_visto = evento_id;
            if (sem_post(sem) == -1) {
                perror("sem_post");
            }
            return 0;
        }

        /* Aplica a regra do "eleito": ativo, menor PID e diferente do alterado. */
        eleito = indice_eleito(shm, pid_alvo);
        if (eleito != -1 && shm->postos[eleito].pid == meu_pid) {
            shm->evento_pendente = 0; /* Marca o evento como já reportado. */
            *ultimo_evento_visto = evento_id;
            sou_eleito = 1;
        }
    } else if (evento_id != 0) {
        /* O evento já foi reportado por outro irmão: atualiza o último visto. */
        *ultimo_evento_visto = evento_id;
    }

    /* Saída da zona crítica. */
    if (sem_post(sem) == -1) {
        perror("sem_post");
    }

    if (sou_eleito == 1) {
        enviar_alerta(fd_alertas, pid_alvo, novo_estado);
        return 1;
    }
    return 0;
}

/*
 * Regista na memória partilhada que este posto mudou de estado.
 * Cria também um evento pendente para que um irmão eleito envie o alerta.
 */
static void assinalar_mudanca_estado(MemPartilhada *shm, sem_t *sem, int meu_indice,
                                     pid_t meu_pid, int novo_estado) {
    if (sem_wait(sem) == -1) {
        perror("sem_wait");
        return;
    }

    shm->postos[meu_indice].estado = novo_estado;
    shm->evento_pendente = 1;
    shm->evento_id++;
    shm->evento_pid = meu_pid;
    shm->evento_novo_estado = novo_estado;

    if (sem_post(sem) == -1) {
        perror("sem_post");
    }
}

/*
 * Atualiza apenas o estado do posto na memória partilhada.
 * Não cria evento de alerta, porque se trata de uma atualização normal.
 */
static void atualizar_estado(MemPartilhada *shm, sem_t *sem, int meu_indice, int estado) {
    if (sem_wait(sem) == -1) {
        perror("sem_wait");
        return;
    }
    shm->postos[meu_indice].estado = estado;
    if (sem_post(sem) == -1) {
        perror("sem_post");
    }
}

/*
 * Procura o índice correspondente a este processo na tabela partilhada,
 * usando o PID como identificador.
 */
static int obter_meu_indice(MemPartilhada *shm, sem_t *sem, pid_t meu_pid) {
    int i;
    int idx = -1;

    if (sem_wait(sem) == -1) {
        perror("sem_wait");
        return -1;
    }
    for (i = 0; i < shm->n_postos; i++) {
        if (shm->postos[i].pid == meu_pid) {
            idx = i;
            break;
        }
    }
    if (sem_post(sem) == -1) {
        perror("sem_post");
    }
    return idx;
}

/*
 * Comportamento de cada processo filho (posto de carregamento).
 * O ciclo é: fornecer potência, sincronizar o estado e, aleatoriamente,
 * entrar em manutenção durante 45 segundos.
 */
static void executar_posto(int indice_inicial, MemPartilhada *shm, sem_t *sem) {
    /* Potências possíveis, em kW, para diferentes modelos de carros elétricos. */
    int potencias[] = {7, 11, 22, 50, 100, 150};
    int n_potencias = 6;
    int fd_carr;          /* Descritor do FIFO de dados. */
    int fd_alertas;       /* Descritor do FIFO de alertas. */
    pid_t meu_pid;        /* PID deste posto. */
    int meu_indice;       /* Posição deste posto na memória partilhada. */
    int ultimo_evento_visto = 0; /* Evita reportar duas vezes o mesmo evento. */
    struct sigaction sa;

    meu_pid = getpid();

    /* Semente diferente para cada filho, usando o PID para evitar sequências iguais. */
    srand((unsigned int)(time(NULL) ^ (unsigned int)meu_pid));

    /* Instala o tratador de sinal para permitir uma terminação limpa. */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler_sinal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction filho SIGTERM");
    }
    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction filho SIGINT");
    }

    /* Abre os FIFOs para escrita; o gestor já os criou. */
    fd_carr = open(PIPE_CARREGAMENTO, O_WRONLY);
    if (fd_carr == -1) {
        perror("filho open pipe_carregamento");
        _exit(EXIT_FAILURE);
    }

    fd_alertas = open(PIPE_ALERTAS, O_WRONLY);
    if (fd_alertas == -1) {
        perror("filho open pipe_alertas");
        close(fd_carr);
        _exit(EXIT_FAILURE);
    }

    /* Confirma a posição na memória partilhada através do PID. */
    meu_indice = indice_inicial;
    if (meu_indice < 0 || shm->postos[meu_indice].pid != meu_pid) {
        meu_indice = obter_meu_indice(shm, sem, meu_pid);
    }

    /* Marca o posto como ativo no estado partilhado. */
    atualizar_estado(shm, sem, meu_indice, ESTADO_ATIVO);

    while (!g_terminar) {
        int potencia;
        int duracao_ciclos;
        int t;
        int entrar_manutencao;

        /* 1. Fornecimento: escolhe uma potência aleatória da lista. */
        potencia = potencias[rand() % n_potencias];

        /* Duração aleatória do carregamento, em intervalos de 1 segundo. */
        duracao_ciclos = (rand() % 10) + 5; /* Entre 5 e 14 segundos. */

        for (t = 0; t < duracao_ciclos && !g_terminar; t++) {
            /*
             * Envia a potência (inteiro em kW) para o FIFO de dados.
             * Formato binário: o inteiro é escrito com write(), tal como
             * se escreveria num ficheiro binário.
             */
            if (write(fd_carr, &potencia, sizeof(potencia)) == -1) {
                if (errno == EINTR) {
                    continue; /* Chamada interrompida por sinal: tenta outra vez. */
                }
                /* Se o pipe fechou, não faz sentido continuar a enviar dados. */
                perror("filho write pipe_carregamento");
                g_terminar = 1;
                break;
            }

            /* Verifica se algum irmão precisa de reportar um evento pendente. */
            verificar_e_reportar(shm, sem, fd_alertas, meu_pid, &ultimo_evento_visto);

            /* Intervalo regular entre envios. */
            sleep(1);
        }

        if (g_terminar) {
            break;
        }

        /* 2. Sincronização: volta a marcar o estado como ativo. */
        atualizar_estado(shm, sem, meu_indice, ESTADO_ATIVO);

        /* 3. Simulação de falha: decisão aleatória sobre entrar em manutenção. */
        entrar_manutencao = rand() % 2; /* 50% de probabilidade. */
        if (entrar_manutencao == 0) {
            int segundos;

            /* Regista a entrada em manutenção e cria o evento para alerta. */
            assinalar_mudanca_estado(shm, sem, meu_indice, meu_pid, ESTADO_MANUTENCAO);

            /*
             * A manutenção dura exatamente 45 segundos, conforme o enunciado.
             * Durante este período o posto não envia potência: apenas dorme.
             */
            for (segundos = 0; segundos < TEMPO_MANUTENCAO && !g_terminar; segundos++) {
                sleep(1);
                /* Um posto em manutenção não pode ser eleito para reportar. */
            }

            if (g_terminar) {
                break;
            }

            /* Fim da manutenção: volta a ativo e gera novo evento para o irmão eleito. */
            assinalar_mudanca_estado(shm, sem, meu_indice, meu_pid, ESTADO_ATIVO);

            /* Pequena pausa para dar tempo a um irmão eleito de enviar o alerta. */
            sleep(1);
            verificar_e_reportar(shm, sem, fd_alertas, meu_pid, &ultimo_evento_visto);
        } else {
            /* Sem manutenção própria, continua atento a eventos dos irmãos. */
            verificar_e_reportar(shm, sem, fd_alertas, meu_pid, &ultimo_evento_visto);
            sleep(1);
        }
    }

    /* Antes de sair, liberta a entrada ocupada na memória partilhada. */
    if (sem_wait(sem) == 0) {
        if (meu_indice >= 0 && meu_indice < shm->n_postos) {
            shm->postos[meu_indice].estado = ESTADO_ATIVO;
            shm->postos[meu_indice].ativo = 0;
        }
        sem_post(sem);
    }

    /* Fecha os descritores e termina sem executar handlers de atexit. */
    close(fd_carr);
    close(fd_alertas);
    _exit(EXIT_SUCCESS);
}

int main(int argc, char *argv[]) {
    int n_postos;
    double fator;
    int shm_fd;              /* Descritor do objeto de memória partilhada. */
    MemPartilhada *shm;      /* Endereço da memória partilhada mapeada. */
    sem_t *sem;              /* Semáforo com nome usado como exclusão mútua. */
    pid_t *pids;             /* Vetor com os PIDs dos processos filhos. */
    int i;
    struct sigaction sa;

    /* Validação dos argumentos da linha de comandos. */
    if (argc < 2) {
        fprintf(stderr, "Uso: %s <N_postos> [fator_horas_sim_por_segundo]\n", argv[0]);
        fprintf(stderr, "Exemplo: %s 3 1.0\n", argv[0]);
        return 1;
    }

    n_postos = atoi(argv[1]);
    if (n_postos <= 0 || n_postos > MAX_POSTOS) {
        fprintf(stderr, "Erro: N deve ser entre 1 e %d\n", MAX_POSTOS);
        return 1;
    }

    fator = FATOR_SIM_DEFAULT;
    if (argc >= 3) {
        fator = atof(argv[2]);
        if (fator <= 0) {
            fprintf(stderr, "Erro: fator deve ser > 0\n");
            return 1;
        }
    }

    /* O pai também trata CTRL+C para libertar os recursos partilhados. */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler_sinal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction SIGINT pai");
        return 1;
    }
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction SIGTERM pai");
        return 1;
    }

    /*
     * Cria a memória partilhada:
     * 1. shm_open() cria/abre o objeto;
     * 2. ftruncate() define o tamanho exato da estrutura;
     * 3. mmap() mapeia o objeto no espaço de endereços do processo.
     */
    shm_fd = shm_open(SHM_NOME, O_CREAT | O_RDWR, 0666);
    if (shm_fd == -1) {
        perror("shm_open");
        return 1;
    }

    if (ftruncate(shm_fd, sizeof(MemPartilhada)) == -1) {
        perror("ftruncate");
        close(shm_fd);
        shm_unlink(SHM_NOME);
        return 1;
    }

    shm = (MemPartilhada *)mmap(NULL, sizeof(MemPartilhada),
                                PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) {
        perror("mmap");
        close(shm_fd);
        shm_unlink(SHM_NOME);
        return 1;
    }

    /* Inicializa a estrutura partilhada antes de criar os filhos. */
    memset(shm, 0, sizeof(MemPartilhada));
    shm->n_postos = n_postos;
    shm->evento_pendente = 0;
    shm->evento_id = 0;
    shm->evento_pid = -1;
    shm->evento_novo_estado = ESTADO_ATIVO;

    /*
     * Cria o semáforo com valor inicial 1 (uma "chave" disponível).
     * O sem_unlink() prévio garante que não ficam resíduos de execuções anteriores.
     */
    if (sem_unlink(SEM_NOME) == -1 && errno != ENOENT) {
        perror("sem_unlink inicial");
    }
    sem = sem_open(SEM_NOME, O_CREAT, 0666, 1);
    if (sem == SEM_FAILED) {
        perror("sem_open");
        munmap(shm, sizeof(MemPartilhada));
        close(shm_fd);
        shm_unlink(SHM_NOME);
        return 1;
    }

    /* Reserva o vetor de PIDs para o pai poder aguardar por todos os filhos. */
    pids = (pid_t *)malloc(sizeof(pid_t) * n_postos);
    if (pids == NULL) {
        perror("malloc pids");
        sem_close(sem);
        sem_unlink(SEM_NOME);
        munmap(shm, sizeof(MemPartilhada));
        close(shm_fd);
        shm_unlink(SHM_NOME);
        return 1;
    }

    /* Cria N processos filhos, um por posto de carregamento. */
    for (i = 0; i < n_postos; i++) {
        pid_t pid;

        pid = fork();
        if (pid == -1) {
            perror("fork");
            /* Se falhar a meio, pede aos filhos já criados que terminem. */
            g_terminar = 1;
            break;
        }

        if (pid == 0) {
            /* Ramo do filho: não precisa do vetor de PIDs do pai. */
            free(pids);
            executar_posto(i, shm, sem);
            /* executar_posto() termina com _exit(); nunca regressa. */
        }

        /* Ramo do pai: regista o novo filho na memória partilhada. */
        pids[i] = pid;
        if (sem_wait(sem) == -1) {
            perror("sem_wait pai init");
        } else {
            shm->postos[i].pid = pid;
            shm->postos[i].estado = ESTADO_ATIVO;
            shm->postos[i].ativo = 1;
            if (sem_post(sem) == -1) {
                perror("sem_post pai init");
            }
        }
    }

    printf("Simulador iniciado com %d posto(s). Fator: %.2f h_sim por segundo real.\n",
           n_postos, fator);
    printf("Prima CTRL+C para terminar.\n");
    fflush(stdout);

    /* O pai aguarda que todos os filhos terminem antes de limpar os recursos. */
    for (i = 0; i < n_postos; i++) {
        if (pids[i] > 0) {
            int status;
            pid_t r;
            do {
                r = waitpid(pids[i], &status, 0);
            } while (r == -1 && errno == EINTR && !g_terminar);
            if (r == -1 && errno != EINTR) {
                perror("waitpid");
            }
        }
    }

    /* Limpeza final da memória partilhada e do semáforo. */
    free(pids);

    if (munmap(shm, sizeof(MemPartilhada)) == -1) {
        perror("munmap");
    }
    if (close(shm_fd) == -1) {
        perror("close shm_fd");
    }
    if (shm_unlink(SHM_NOME) == -1) {
        perror("shm_unlink");
    }

    if (sem_close(sem) == -1) {
        perror("sem_close");
    }
    if (sem_unlink(SEM_NOME) == -1) {
        perror("sem_unlink");
    }

    printf("Simulador terminado.\n");
    return 0;
}
