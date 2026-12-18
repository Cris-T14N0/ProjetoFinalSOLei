# Trabalho Prático de Sistemas Operativos - Simulação de Postos de Carregamento

Este README explica a estrutura do projeto, o papel de cada ficheiro e como compilar e executar o sistema em **Linux**.

## 1. Ficheiros do projeto

| Ficheiro | Função |
|---|---|
| `common.h` | Cabeçalho comum aos dois programas. Define os nomes dos FIFOs, da memória partilhada e do semáforo, além das estruturas `PostoInfo` e `MemPartilhada` e das constantes do simulador. |
| `gestor_energia.c` | Programa servidor. Cria os dois Named Pipes, lê os dois canais com `select()`, acumula a energia fornecida, apresenta os dados e os alertas no ecrã e remove os FIFOs ao terminar. |
| `simulador_postos_carregamento.c` | Programa que cria os postos. O processo pai valida os argumentos, cria a memória partilhada e o semáforo, cria `N` processos filhos com `fork()` e aguarda por todos com `waitpid()`. Cada filho simula um posto de carregamento. |
| `Makefile` | Automatiza a compilação. Com `make` cria os dois executáveis; com `make clean` remove-os. |
| `gestor_energia` | Executável gerado a partir de `gestor_energia.c`. |
| `simulador_postos_carregamento` | Executável gerado a partir de `simulador_postos_carregamento.c`. |
| `README.md` | Este ficheiro de explicação e instruções. |

## 2. Arquitetura do sistema

O sistema é composto por **dois programas independentes**, que devem correr em **terminais diferentes**:

1. `gestor_energia` - componente central de monitorização.
2. `simulador_postos_carregamento` - cria e gere os postos de carregamento.

A comunicação entre eles é feita por dois FIFOs (Named Pipes) criados pelo gestor:

- `/tmp/pipe_carregamento` - canal de dados. Os postos enviam inteiros com a potência fornecida, em kW.
- `/tmp/pipe_alertas` - canal de alertas. Os postos enviam mensagens de texto sobre entradas e saídas de manutenção.

O estado de todos os postos (PID, estado ativo/manutenção e evento pendente) é guardado numa **memória partilhada** POSIX (`shm_open`, `ftruncate`, `mmap`). O acesso concorrente a essa memória é protegido por um **semáforo com nome** (`sem_open`, `sem_wait`, `sem_post`).

## 3. Como compilar

Na pasta do projeto:

```bash
make
```

O Makefile invoca o compilador com:

```bash
gcc -Wall -Wextra -pedantic -std=c11 ...
```

e liga as bibliotecas necessárias (`-lrt -pthread`).

Para remover os executáveis:

```bash
make clean
```

## 4. Como executar

### Terminal 1 - iniciar primeiro o gestor

```bash
./gestor_energia [fator]
```

Exemplo:

```bash
./gestor_energia 1.0
```

O parâmetro `fator` é opcional. Por omissão é `1.0`, isto é, cada amostra de 1 segundo real corresponde a 1 hora simulada. Para seguir o exemplo do enunciado em que **1 minuto real equivale a 24 horas simuladas**, deve usar:

```bash
./gestor_energia 0.4
```

Ao arrancar, o gestor cria os dois FIFOs e fica à espera de dados. Não é necessário iniciar o simulador primeiro.

### Terminal 2 - iniciar o simulador

```bash
./simulador_postos_carregamento <N> [fator]
```

Exemplo com três postos:

```bash
./simulador_postos_carregamento 3 0.4
```

- `N` é o número de postos a criar e tem de estar entre `1` e `128`.
- O `fator` é opcional e é apresentado no arranque como referência do tempo simulado. O cálculo da energia é feito no gestor.

### Ordem correta

1. Compilar com `make`.
2. Executar `./gestor_energia ...` no primeiro terminal.
3. Executar `./simulador_postos_carregamento <N> ...` no segundo terminal.
4. Terminar com `CTRL+C`.

## 5. O que acontece durante a execução

### No gestor

O gestor usa `select()` para monitorizar os dois FIFOs ao mesmo tempo, sem ficar bloqueado à espera de apenas um deles - este é o requisito extra do enunciado.

Sempre que recebe uma potência maior que zero, calcula:

```text
energia (kWh simuladas) = potência (kW) x fator (horas simuladas por amostra)
```

e apresenta no ecrã, por exemplo:

```text
[DADOS] Energia total fornecida: 2400.00 kWh_sim | Potência a ser fornecida: 100 kW
```

Quando recebe uma mensagem do canal de alertas, apresenta-a com destaque:

```text
[ALERTA] O posto de carregamento 1234 entrou em manutenção.
```

O número `1234` corresponde ao PID do posto que mudou de estado.

### No simulador

Cada processo filho (posto de carregamento) executa ciclicamente:

1. Escolhe aleatoriamente uma potência da lista `{7, 11, 22, 50, 100, 150}` kW.
2. Envia esse inteiro para `/tmp/pipe_carregamento` em intervalos regulares de 1 segundo.
3. Atualiza o seu estado na memória partilhada.
4. Decide aleatoriamente se entra em manutenção.
5. Se entrar em manutenção, dorme durante exatamente 45 segundos e não carrega nenhum veículo.
6. Ao terminar a manutenção, volta ao estado ativo e gera um novo evento.

### Protocolo dos alertas

A regra estrita do enunciado é respeitada: **quem sofre a alteração não envia o alerta**.

O alerta é enviado pelo irmão que satisfaz cumulativamente duas condições:

1. Está ativo, ou seja, não está em manutenção.
2. Tem o menor PID entre todos os postos ativos.

As mensagens enviadas são:

```text
O posto de carregamento <PID> entrou em manutenção.
O posto de carregamento <PID> terminou a manutenção.
```

## 6. Terminação e limpeza

- Prima `CTRL+C` no terminal do gestor: os tratadores de sinal (`sigaction`) assinalam a terminação, o ciclo principal termina, os descritores são fechados e os FIFOs são removidos com `unlink()`.
- Prima `CTRL+C` no terminal do simulador: o pai e os filhos terminam de forma limpa. O pai liberta a memória partilhada com `munmap()`/`shm_unlink()` e fecha/remove o semáforo com `sem_close()`/`sem_unlink()`.

Se o gestor for encerrado antes do simulador, os filhos podem apresentar erros ao escrever no FIFO e terminam. Nesse caso, basta voltar a iniciar o gestor.

## 7. Notas sobre as técnicas usadas

O código foi escrito com as técnicas apresentadas nas aulas:

- `fork()` / `waitpid()` - criação e espera de processos.
- `mkfifo()` / `open()` / `read()` / `write()` / `close()` - comunicação por Named Pipes.
- `shm_open()` / `ftruncate()` / `mmap()` / `munmap()` / `shm_unlink()` - memória partilhada.
- `sem_open()` / `sem_wait()` / `sem_post()` / `sem_close()` / `sem_unlink()` - sincronização.
- `select()` com `FD_ZERO`, `FD_SET` e `FD_ISSET` - monitorização simultânea dos dois pipes.
- `sigaction()` - tratamento de `SIGINT` e `SIGTERM`.

Todas as chamadas ao sistema têm o respetivo valor de retorno verificado e os erros são tratados com `perror()`. Os comentários no código explicam as decisões tomadas na implementação.
