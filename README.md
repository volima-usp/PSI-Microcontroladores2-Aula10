# PSI-Microcontroladores2-Aula10
Atividade: Comunicação UART

# Projeto UART – Atividade em Duplas (Echo Bot + Async API)

## 1. Informações Gerais

* Dupla:

  * Integrante 1: Vitor Oliveira Lima
  * Integrante 2:

* Objetivo: implementar, testar e documentar aplicações de comunicação UART baseadas nos exemplos oficiais “echo_bot” e “async_api”, utilizando desenvolvimento orientado a testes, diagramas de sequência D2 e registro de evidências.

---

# 2. Estrutura Esperada do Repositório

```
README.md
src/

docs/
  evidence/
  sequence-diagrams/

```

---

# 3. Etapa 1 – Echo Bot (UART Polling/Interrupt)

## 3.1 Descrição do Funcionamento

Descrever aqui de forma textual o comportamento esperado baseado no exemplo oficial.
Link usado como referência:
[https://docs.zephyrproject.org/latest/samples/drivers/uart/echo_bot/README.html](https://docs.zephyrproject.org/latest/samples/drivers/uart/echo_bot/README.html)

## 3.2 Casos de Teste Planejados (TDD)

### CT1 – Eco básico

* Entrada: uma palavra qualquer
* Saída esperada: a mesma palavra qualquer
* Critério de Aceitação: a mesma palavra criada devolvida no terminal

### CT2 – Linha vazia
* Entrada: nada.
* Saída esperada: nada de volta, já que ele não considera o "\r" um caractere.
* Critério de Aceitação: sem echo de volta.


### CT3 – Linha longa
* Entrada: uma linha muito longa.
* Saída esperada: uma linha cortada, visto que o tamanho do buffer "corta" a mensagem.
* Critério de Aceitação: mensagem menor que a original.


## 3.3 Implementação
- **Arquivo(s) modificados:** `src/main.c`, `zephyr/prj.conf`, `platformio.ini`
- **Justificativa das alterações:**
  - `platformio.ini`: Configuração do ambiente para a placa `frdm_kl25z` com `framework = zephyr` e `monitor_speed = 115200`.
  - `zephyr/prj.conf`: Habilitação do subsistema serial (`CONFIG_SERIAL=y`) e do modo orientado a interrupções (`CONFIG_UART_INTERRUPT_DRIVEN=y`).
  - `src/main.c`: Implementação do *callback* de interrupção RX (`serial_cb`) atrelado ao nó `zephyr_console` (UART0 via OpenSDA), utilizando uma fila de mensagens (`k_msgq`) com tamanho `MSG_SIZE = 32` para desacoplar a recepção em ISR da transmissão em *polling* (`uart_poll_out`) na *thread* principal.
  
## 3.4 Evidências de Funcionamento

Salvar evidências em `docs/evidence/echo_bot/`.

Exemplo de referência no README:

```
[Link para o log CT1](docs/evidence/echo_bot/ct1_output.txt)
```

Adicionar aqui pequenos trechos ilustrativos:

```
Hello! I'm your echo bot. Tell me something and press enter:
Echo: Hello World!
```

## 3.5 Diagramas de Sequência D2

Vide material de apoio: https://d2lang.com/tour/sequence-diagrams/

Adicionar arquivos (diagrama completo e o código-base para geração do diagrama) em `docs/sequence-diagrams/`.

---

# 4. Etapa 2 – Async API (Transmissão/Recepção Assíncrona)

## 4.1 Descrição do Funcionamento

A aplicação **Async API** utiliza a interface assíncrona de UART do Zephyr RTOS (`uart_tx` e `uart_rx_enable`), projetada para transferir blocos de dados diretamente entre a memória e o periférico (via DMA ou *ring buffers* gerenciados pelo driver) com mínima intervenção da CPU.

O fluxo de execução opera em um ciclo periódico de 5 segundos alternando entre transmissão e recepção:
1. **Fase de Transmissão (TX):** A *thread* principal dispara o envio assíncrono de 3 pacotes de tamanho fixo (`uart_tx`) e aguarda em um semáforo (`tx_done`). Quando o hardware conclui o envio, o *callback* recebe o evento `UART_TX_DONE` e libera a *thread*.
2. **Fase de Recepção (RX):** Em seguida, a recepção assíncrona é habilitada (`uart_rx_enable`) com um *buffer* e um tempo limite (*timeout*) de inatividade. À medida que bytes chegam, o *callback* dispara o evento `UART_RX_RDY`, imprimindo os dados recebidos em formatos hexadecimal (HEX) e ASCII. Quando o *buffer* enche ou o *timeout* expira, ocorre o evento `UART_RX_DISABLED`, encerrando a janela de escuta e aguardando o próximo ciclo de 5 segundos.

## 4.2 Casos de Teste Planejados (TDD)

### CT1 – Transmissão de pacotes a cada 5s
- **Entrada:** Inicialização do firmware com interface UART configurada em modo assíncrono.
- **Saída esperada:** Log no console exibindo `Loop X:`, `Sending 3 packets (packet size: 5)` seguido de `Packet: 0`, `Packet: 1` e `Packet: 2`.
- **Critério de Aceitação:** Todos os 3 pacotes devem ser transmitidos integralmente sem perda de bytes e o evento `UART_TX_DONE` deve ser acionado ao final da rajada.

### CT2 – Recepção
- **Entrada:** Envio de uma sequência de bytes (ex: `"Hello"` ou retorno via *loopback*) durante a janela em que `RX is now enabled`.
- **Saída esperada:** Disparo do evento `UART callback: RX_RDY` exibindo os bytes correspondentes em hexadecimal (`Data (HEX): 48 65 6C 6C 6F`) e texto (`Data (ASCII): Hello`).
- **Critério de Aceitação:** Os dados recebidos devem corresponder exatamente aos bytes transmitidos na entrada, encerrando a janela de recepção com `UART_RX_DISABLED` após o *timeout* ou preenchimento do *buffer*.

### CT3 – Verificação de timing dos 5s
- **Entrada:** Execução contínua da aplicação por pelo menos 3 ciclos completos (`Loop 0`, `Loop 1`, `Loop 2`), monitorando os *timestamps* do terminal serial.
- **Saída esperada:** Intervalo aproximado de 5 segundos entre o término da janela de RX de um ciclo e o início da transmissão (`Loop N:`) do ciclo seguinte.
- **Critério de Aceitação:** O atraso controlado por `k_sleep(K_SECONDS(5))` deve manter a periodicidade esperada sem travamentos ou bloqueios indefinidos nos semáforos de sincronização.

## 4.3 Implementação
- **Arquivos modificados:** `src/main.c`, `zephyr/prj.conf`, `zephyr/app.overlay` (se aplicável).
- **Motivos/Justificativas:** Habilitação da API assíncrona de UART (`CONFIG_UART_ASYNC_API=y`) e uso de eventos de *callback* (`UART_TX_DONE`, `UART_RX_RDY`, `UART_RX_DISABLED`) sincronizados via semáforos do kernel (`k_sem`) para gerenciar a alternância entre TX e RX sem *polling* ativo da CPU.

## 4.4 Evidências de Funcionamento

Salvar em `docs/evidence/async_api/`.

Exemplo:

```
Loop 0:
Sending 3 packets (packet size: 5)
Packet: 0
Packet: 1
Packet: 2
```

Ou:

```
RX is now enabled
UART callback: RX_RDY
Data (HEX): 48 65 6C 6C 6F
Data (ASCII): Hello
```

## 4.5 Diagramas de Sequência D2

Vide material de referência: https://d2lang.com/tour/sequence-diagrams/

Adicionar arquivos (diagrama completo e o código-base para geração do diagrama) em `docs/sequence-diagrams/`.

---

# 5. Conclusões da Dupla

* O que deu certo:
* O que foi mais desafiador:
