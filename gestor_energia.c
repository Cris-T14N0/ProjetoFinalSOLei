/*
 * gestor_energia.c
 * Componente central do sistema: monitoriza o carregamento e recebe os alertas.
 *
 * Uso: ./gestor_energia [fator_horas_sim_por_amostra]
 *   fator - (opcional) horas simuladas por cada segundo real (por omissão 1.0)
 *
 * Técnicas usadas, conforme a matéria da disciplina:
 * - mkfifo() para criar os Named Pipes;
 * - open()/read()/close() para ler dos FIFOs;
 * - unlink() para remover os FIFOs ao terminar;
 * - select() para não bloquear à espera de apenas um pipe (requisito extra);
 * - sigaction() para tratar o CTRL+C de forma limpa.
 */

#include "common.h"

/* Sinalizador assinalado pelo tratador de sinal quando o utilizador pede saída. */
static volatile sig_atomic_t g_terminar = 0;

/* Caminhos dos FIFOs, guardados em variáveis globais para serem usados na limpeza. */
static const char *g_pipe_carr = PIPE_CARREGAMENTO;
static const char *g_pipe_alertas = PIPE_ALERTAS;

/*
 * Tratador de sinal.
 * Não limpa diretamente os recursos porque isso não é seguro dentro de um
 * tratador de sinal; apenas assinala que o ciclo principal deve terminar.
 */
static void handler_sigint(int sig) {
    (void)sig; /* O valor do sinal não é necessário neste tratador. */
    g_terminar = 1;
}

/*
 * Instala os tratadores para SIGINT (CTRL+C) e SIGTERM.
 * Não é usado SA_RESTART para que select()/read() possam ser interrompidos
 * e o programa possa reagir rapidamente ao pedido de terminação.
 */
static void instalar_handler(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction SIGINT");
        exit(EXIT_FAILURE);
    }
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction SIGTERM");
        exit(EXIT_FAILURE);
    }
}

/*
 * Remove os Named Pipes do sistema de ficheiros.
 * Esta limpeza é feita ao terminar, como pedido no enunciado.
 * Se o ficheiro já não existir (ENOENT), não é considerado erro.
 */
static void limpar_pipes(void) {
    if (unlink(g_pipe_carr) == -1) {
        if (errno != ENOENT) {
            perror("unlink pipe_carregamento");
        }
    }
    if (unlink(g_pipe_alertas) == -1) {
        if (errno != ENOENT) {
            perror("unlink pipe_alertas");
        }
    }
}

/*
 * Abre um FIFO apenas para leitura.
 * Usa O_NONBLOCK para a abertura não ficar presa enquanto não há um escritor;
 * a espera pelos dados é depois feita com select().
 * Devolve o descritor de ficheiro ou -1 em caso de erro.
 */
static int abrir_fifo_leitura(const char *nome) {
    int fd;

    fd = open(nome, O_RDONLY | O_NONBLOCK);
    if (fd == -1) {
        perror("open fifo leitura");
        return -1;
    }
    return fd;
}

/*
 * Processa os dados recebidos do pipe de carregamento.
 * Os postos enviam inteiros (potência em kW) com write(), pelo que é
 * necessário reconstruir os inteiros a partir dos bytes lidos.
 * A energia acumulada é apresentada no ecrã a cada valor recebido.
 */
static void processar_dados_carregamento(const char *buf, ssize_t n,
                                         double fator,
                                         double *energia_total_kwh,
                                         double *potencia_atual_kw) {
    static char acum[sizeof(int) * 1024]; /* Bytes ainda não processados. */
    static size_t tam = 0;                /* Quantidade de bytes no acumulador. */
    size_t inicio;

    if (n <= 0) {
        return; /* Nada a processar. */
    }

    /* Junta os bytes recém-lidos aos que ficaram por completar. */
    if ((size_t)n > sizeof(acum) - tam) {
        tam = 0; /* Em caso de anomalia, descarta o conteúdo antigo. */
    }
    memcpy(acum + tam, buf, (size_t)n);
    tam += (size_t)n;

    /* Enquanto houver bytes suficientes, reconstrói um inteiro (sizeof(int)). */
    inicio = 0;
    while (tam - inicio >= sizeof(int)) {
        int potencia;

        memcpy(&potencia, acum + inicio, sizeof(int));
        inicio += sizeof(int);

        /* O enunciado indica que apenas valores maiores que zero são somados. */
        if (potencia > 0) {
            /*
             * Cada valor recebido corresponde a um intervalo de 1 segundo real.
             * O fator indica quantas horas simuladas decorrem nesse intervalo.
             * Energia (kWh simuladas) = potência (kW) x horas simuladas.
             * Exemplo do enunciado: 100 kW durante 1 min com fator 24 h/min
             * dão 2400 kWh simuladas, o que corresponde a 0,4 h por segundo.
             */
            *energia_total_kwh += (double)potencia * fator;
            *potencia_atual_kw = (double)potencia;

            printf("[DADOS] Energia total fornecida: %.2f kWh_sim | Potência a ser fornecida: %.0f kW\n",
                   *energia_total_kwh, *potencia_atual_kw);
            fflush(stdout); /* Garante que a mensagem aparece imediatamente no ecrã. */
        }
    }

    /* Guarda os bytes que ainda não formam um inteiro completo. */
    if (inicio < tam) {
        size_t resto = tam - inicio;
        memmove(acum, acum + inicio, resto);
        tam = resto;
    } else {
        tam = 0;
    }
}

/*
 * Processa as mensagens de texto recebidas do pipe de alertas.
 * Tal como no canal de dados, podem chegar mensagens divididas em várias
 * leituras, pelo que se usa um acumulador e se processam apenas linhas completas.
 */
static void processar_alertas(const char *buf, ssize_t n) {
    static char acum[4096]; /* Texto ainda não processado. */
    static size_t tam = 0;  /* Quantidade de caracteres no acumulador. */
    size_t i;
    size_t inicio;

    if (n <= 0) {
        return;
    }

    /* Protege contra overflow do acumulador. */
    if ((size_t)n > sizeof(acum) - 1 - tam) {
        tam = 0;
    }
    memcpy(acum + tam, buf, (size_t)n);
    tam += (size_t)n;
    acum[tam] = '\0';

    /* Cada '\n' delimita uma mensagem de alerta completa. */
    inicio = 0;
    for (i = 0; i < tam; i++) {
        if (acum[i] == '\n') {
            char linha[MAX_MSG];
            size_t len = i - inicio;

            if (len >= sizeof(linha)) {
                len = sizeof(linha) - 1;
            }
            memcpy(linha, acum + inicio, len);
            linha[len] = '\0';

            if (len > 0) {
                printf("[ALERTA] %s\n", linha);
                fflush(stdout);
            }

            inicio = i + 1;
        }
    }

    /* Guarda o que ficou por terminar (sem '\n') para a próxima leitura. */
    if (inicio < tam) {
        size_t resto = tam - inicio;
        memmove(acum, acum + inicio, resto);
        tam = resto;
        acum[tam] = '\0';
    } else {
        tam = 0;
        acum[0] = '\0';
    }
}

int main(int argc, char *argv[]) {
    int fd_carr = -1;                    /* Descritor do FIFO de dados. */
    int fd_alertas = -1;                 /* Descritor do FIFO de alertas. */
    double energia_total_kwh = 0.0;      /* Energia acumulada em kWh simulados. */
    double potencia_atual_kw = 0.0;      /* Última potência recebida, em kW. */
    double fator;

    /*
     * Fator de conversão: horas simuladas por cada amostra (1 segundo real).
     * Exemplos do enunciado:
     * - 1 minuto real = 24 horas simuladas -> fator = 24/60 = 0,4 h/s;
     * - 1 hora real = 24 horas simuladas -> fator = 24/3600.
     * Por omissão usa-se 1.0, para se ver o efeito rapidamente numa demonstração.
     */
    fator = 1.0;
    if (argc >= 2) {
        fator = atof(argv[1]);
        if (fator <= 0) {
            fprintf(stderr, "Erro: fator deve ser > 0\n");
            fprintf(stderr, "Uso: %s [fator_horas_sim_por_amostra]\n", argv[0]);
            return 1;
        }
    }

    /* Prepara a terminação limpa por CTRL+C ou SIGTERM. */
    instalar_handler();

    /* Remove FIFOs de execuções anteriores, se existirem. */
    if (unlink(g_pipe_carr) == -1 && errno != ENOENT) {
        perror("unlink pipe_carregamento inicial");
    }
    if (unlink(g_pipe_alertas) == -1 && errno != ENOENT) {
        perror("unlink pipe_alertas inicial");
    }

    /* Cria os dois Named Pipes pedidos no enunciado. */
    if (mkfifo(g_pipe_carr, 0666) == -1) {
        perror("mkfifo pipe_carregamento");
        return 1;
    }
    if (mkfifo(g_pipe_alertas, 0666) == -1) {
        perror("mkfifo pipe_alertas");
        unlink(g_pipe_carr);
        return 1;
    }

    /* Mensagens de arranque, para indicar ao utilizador que os canais estão prontos. */
    printf("Gestor de energia iniciado.\n");
    printf("Pipe dados: %s\n", g_pipe_carr);
    printf("Pipe alertas: %s\n", g_pipe_alertas);
    printf("Fator: %.4f horas simuladas por amostra (1 segundo real)\n", fator);
    printf("A aguardar dados...\n");
    fflush(stdout);

    /*
     * Abre os FIFOs para leitura em modo não bloqueante.
     * O bloqueio real é feito por select(), que espera por atividade
     * em qualquer um dos dois descritores.
     */
    fd_carr = abrir_fifo_leitura(g_pipe_carr);
    if (fd_carr == -1) {
        limpar_pipes();
        return 1;
    }
    fd_alertas = abrir_fifo_leitura(g_pipe_alertas);
    if (fd_alertas == -1) {
        close(fd_carr);
        limpar_pipes();
        return 1;
    }

    /* Ciclo principal: monitoriza os dois pipes com select(). */
    while (!g_terminar) {
        fd_set readfds;
        int maxfd;
        int ret;
        struct timeval tv;

        /* Reabre os FIFOs se algum tiver sido fechado após um EOF. */
        if (fd_carr == -1) {
            fd_carr = abrir_fifo_leitura(g_pipe_carr);
        }
        if (fd_alertas == -1) {
            fd_alertas = abrir_fifo_leitura(g_pipe_alertas);
        }

        /* Prepara o conjunto de descritores com atividade de leitura pretendida. */
        FD_ZERO(&readfds);
        FD_SET(fd_carr, &readfds);
        FD_SET(fd_alertas, &readfds);

        /* select() exige o maior descritor + 1 como primeiro argumento. */
        maxfd = fd_carr;
        if (fd_alertas > maxfd) {
            maxfd = fd_alertas;
        }

        /* Limite de tempo de 1 segundo para o ciclo não ficar indefinidamente parado. */
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        ret = select(maxfd + 1, &readfds, NULL, NULL, &tv);
        if (ret == -1) {
            if (errno == EINTR) {
                continue; /* Interrompido por sinal, por exemplo SIGINT. */
            }
            perror("select");
            break;
        }

        if (ret == 0) {
            continue; /* Tempo esgotado sem dados: volta a monitorizar. */
        }

        /* FD_ISSET indica qual dos FIFOs ficou pronto para leitura. */
        if (FD_ISSET(fd_carr, &readfds)) {
            char buf[1024];
            ssize_t n;

            n = read(fd_carr, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                processar_dados_carregamento(buf, n, fator, &energia_total_kwh, &potencia_atual_kw);
            } else if (n == 0) {
                /*
                 * EOF: não existe qualquer escritor ligado neste momento.
                 * Fecha e reabre o FIFO para aceitar novos postos mais tarde.
                 */
                close(fd_carr);
                fd_carr = abrir_fifo_leitura(g_pipe_carr);
                if (fd_carr == -1) {
                    break;
                }
            } else {
                if (errno != EAGAIN && errno != EINTR) {
                    perror("read pipe_carregamento");
                }
            }
        }

        /* O mesmo procedimento para o canal de alertas. */
        if (FD_ISSET(fd_alertas, &readfds)) {
            char buf[1024];
            ssize_t n;

            n = read(fd_alertas, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                processar_alertas(buf, n);
            } else if (n == 0) {
                /* EOF: reabre o FIFO para aceitar novos escritores. */
                close(fd_alertas);
                fd_alertas = abrir_fifo_leitura(g_pipe_alertas);
                if (fd_alertas == -1) {
                    break;
                }
            } else {
                if (errno != EAGAIN && errno != EINTR) {
                    perror("read pipe_alertas");
                }
            }
        }
    }

    /* Limpeza final: fecha descritores e remove os FIFOs do sistema de ficheiros. */
    if (fd_carr != -1) {
        close(fd_carr);
    }
    if (fd_alertas != -1) {
        close(fd_alertas);
    }
    limpar_pipes();

    printf("\nGestor de energia terminado. Energia total: %.2f kWh (sim)\n", energia_total_kwh);
    return 0;
}
